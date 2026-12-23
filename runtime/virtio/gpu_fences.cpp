// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu_fences.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <system_error>

namespace uml::ohos {
namespace {

using uml::gpu::protocol::GpuResponse;
using uml::gpu::fencePollSchedule;

constexpr auto FenceTimeout = std::chrono::seconds(15);

void addDescriptor(int queue, int fd)
{
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.fd = fd;
    if (epoll_ctl(queue, EPOLL_CTL_ADD, fd, &event) < 0)
        throw std::system_error(errno, std::generic_category(), "register GPU event descriptor");
}

} // namespace

GpuFences::GpuFences(int scanoutFd)
    : events_(epoll_create1(EPOLL_CLOEXEC)), timer_(timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)),
      scanoutFd_(scanoutFd)
{
    if (events_.get() < 0 || timer_.get() < 0)
        throw std::system_error(errno, std::generic_category(), "create GPU event descriptors");
    addDescriptor(events_.get(), timer_.get());
    if (scanoutFd >= 0)
        addDescriptor(events_.get(), scanoutFd);
    entries_.reserve(capacity_);
}

std::uint32_t GpuFences::add(std::uint64_t requestId, uml::gpu::protocol::GpuControlHeader response,
    std::uint32_t context, std::uint32_t ring, Clock::time_point now)
{
    // The ctx0 API takes an int. Do not reuse a cookie still in the queue.
    do {
        nextCookie_ = nextCookie_ % std::numeric_limits<int>::max() + 1;
    } while (std::any_of(entries_.begin(), entries_.end(),
        [this](const Entry &entry) { return entry.cookie == nextCookie_; }));
    expeditePoll(now);
    entries_.push_back({requestId, response, context, ring, nextCookie_, now + FenceTimeout});
    if (pendingRenderer_++ == 0)
        lastPoll_ = now;
    return nextCookie_;
}

bool GpuFences::watchSyncFile(std::uint64_t requestId, uml::gpu::protocol::GpuControlHeader response,
    uml::platform::UniqueDescriptor &syncFile)
{
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.fd = syncFile.get();
    if (epoll_ctl(events_.get(), EPOLL_CTL_ADD, syncFile.get(), &event) < 0)
        return false;
    entries_.push_back({requestId, response, 0, 0, 0, Clock::time_point::max(), false, std::move(syncFile)});
    return true;
}

void GpuFences::retire(std::uint32_t context, std::uint32_t ring, std::uint64_t cookie) noexcept
{
    const auto last = std::find_if(entries_.begin(), entries_.end(), [=](const Entry &entry) {
        return entry.cookie && entry.context == context && entry.ring == ring && entry.cookie == cookie;
    });
    if (last == entries_.end())
        return;

    // ctx0 may coalesce fences. A signal only retires earlier work on its own ring.
    for (auto current = entries_.begin(); current != std::next(last); ++current) {
        if (current->cookie && current->context == context && current->ring == ring)
            complete(*current, GpuResponse::okNoData);
    }
}

void GpuFences::fail(std::uint32_t cookie) noexcept
{
    const auto entry = std::find_if(entries_.begin(), entries_.end(),
        [cookie](const Entry &candidate) { return candidate.cookie == cookie; });
    if (entry != entries_.end())
        complete(*entry, GpuResponse::errorUnspecified);
}

void GpuFences::forgetContext(std::uint32_t context) noexcept
{
    for (auto &entry : entries_) {
        if (entry.cookie && entry.context == context)
            complete(entry, GpuResponse::errorInvalidContext);
    }
}

std::size_t GpuFences::expire(Clock::time_point now) noexcept
{
    std::size_t expired = 0;
    for (auto &entry : entries_) {
        if (!entry.ready && entry.cookie && entry.deadline <= now) {
            complete(entry, GpuResponse::errorUnspecified);
            ++expired;
        }
    }
    return expired;
}

void GpuFences::complete(Entry &entry, GpuResponse response) noexcept
{
    if (entry.ready)
        return;
    entry.response.type = static_cast<std::uint32_t>(response);
    entry.ready = true;
    if (entry.cookie)
        --pendingRenderer_;
}

bool GpuFences::hasCompletion() const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(), [](const Entry &entry) { return entry.ready; });
}

bool GpuFences::takeCompletion(uml::virtio::VhostUserQueueCompletion &completion)
{
    const auto entry = std::find_if(entries_.begin(), entries_.end(),
        [](const Entry &candidate) { return candidate.ready; });
    if (entry == entries_.end())
        return false;
    completion = {entry->requestId, uml::virtio::toBytes(entry->response)};
    entries_.erase(entry);
    if (pendingRenderer_ == 0 && !rendererHasWork_)
        stopPoll();
    return true;
}

GpuFences::Events GpuFences::drainEvents()
{
    std::array<epoll_event, 8> events{};
    int count;
    do {
        count = epoll_wait(events_.get(), events.data(), events.size(), 0);
    } while (count < 0 && errno == EINTR);
    if (count < 0)
        throw std::system_error(errno, std::generic_category(), "poll GPU event descriptors");

    Events result;
    for (int index = 0; index < count; ++index) {
        const auto &event = events[index];
        if (event.data.fd == timer_.get()) {
            std::uint64_t ticks = 0;
            if (read(timer_.get(), &ticks, sizeof(ticks)) == sizeof(ticks)) {
                pollDeadline_.disarmed();
                result.timer = pendingRenderer_ != 0 || rendererHasWork_;
            }
        } else if (event.data.fd == scanoutFd_) {
            if (event.events & (EPOLLERR | EPOLLHUP))
                (void)epoll_ctl(events_.get(), EPOLL_CTL_DEL, event.data.fd, nullptr);
            result.scanout = true;
        } else {
            const auto entry = std::find_if(entries_.begin(), entries_.end(), [&event](const Entry &pending) {
                return pending.syncFile.get() == event.data.fd;
            });
            if (entry != entries_.end()) {
                (void)epoll_ctl(events_.get(), EPOLL_CTL_DEL, event.data.fd, nullptr);
                entry->syncFile.reset();
                complete(*entry, event.events & (EPOLLERR | EPOLLHUP) ?
                    GpuResponse::errorUnspecified : GpuResponse::okNoData);
            }
        }
    }
    return result;
}

void GpuFences::trackRendererWork(Clock::time_point now)
{
    if (rendererHasWork_)
        return;
    rendererHasWork_ = true;
    expeditePoll(now);
}

bool GpuFences::rendererPollDue(Clock::time_point now) const noexcept
{
    return pendingRenderer_ != 0 &&
        now - lastPoll_ >= std::chrono::microseconds(fencePollSchedule.front());
}

void GpuFences::finishPoll(Clock::time_point now, bool timerTick, bool progressed, bool rendererHasWork)
{
    lastPoll_ = now;
    rendererHasWork_ = rendererHasWork;
    if (pendingRenderer_ == 0 && !rendererHasWork_) {
        stopPoll();
    } else if (progressed) {
        expeditePoll(now);
    } else if (timerTick) {
        busyPolls_ = std::min(busyPolls_ + 1, fencePollSchedule.size() - 1);
        armPoll(now);
    }
}

void GpuFences::armPoll(Clock::time_point now)
{
    pollDeadline_.arm(now, fencePollSchedule[busyPolls_], [this](std::intptr_t microseconds) {
        itimerspec schedule{};
        schedule.it_value.tv_nsec = microseconds * 1000;
        if (timerfd_settime(timer_.get(), 0, &schedule, nullptr) < 0)
            throw std::system_error(errno, std::generic_category(), "arm GPU fence timer");
    });
}

void GpuFences::expeditePoll(Clock::time_point now)
{
    busyPolls_ = 0;
    if (pollDeadline_.needsBringingForward(now))
        armPoll(now);
}

void GpuFences::stopPoll() noexcept
{
    if (pollDeadline_.deadline()) {
        const itimerspec stopped{};
        (void)timerfd_settime(timer_.get(), 0, &stopped, nullptr);
        pollDeadline_.disarmed();
    }
    busyPolls_ = 0;
}

void GpuFences::reset() noexcept
{
    for (const auto &entry : entries_) {
        if (entry.syncFile.get() >= 0)
            (void)epoll_ctl(events_.get(), EPOLL_CTL_DEL, entry.syncFile.get(), nullptr);
    }
    entries_.clear();
    pendingRenderer_ = 0;
    rendererHasWork_ = false;
    stopPoll();
}

} // namespace uml::ohos
