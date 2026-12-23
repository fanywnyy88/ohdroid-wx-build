// SPDX-License-Identifier: GPL-2.0-or-later
// HostEvents adapted from Kernarium 538de0dddaa0af5779bfbf7bb8e12e0938c3389a,
// darwin/device/vsock/host_events.cpp, for OHOS epoll and eventfd.
// Drain timers follow Kernarium cd78628b3f52009833bd8ca50648be0bac635c8a.
#include "host_events.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <system_error>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace uml::vsock {
namespace {

int checkedDescriptor(int descriptor)
{
    if (descriptor < 0)
        throw std::system_error(errno, std::generic_category(), "creating the vsock readiness descriptor");
    return descriptor;
}

int control(int queue, int operation, int descriptor, epoll_event *event)
{
    int result;
    do {
        result = epoll_ctl(queue, operation, descriptor, event);
    } while (result < 0 && errno == EINTR);
    return result;
}

bool consumeCounter(int descriptor)
{
    std::uint64_t value;
    ssize_t count;
    do {
        count = read(descriptor, &value, sizeof(value));
    } while (count < 0 && errno == EINTR);
    if (count < 0 && errno != EAGAIN)
        throw std::system_error(errno, std::generic_category(), "reading a vsock event counter");
    return count == static_cast<ssize_t>(sizeof(value));
}

} // namespace

HostEvents::HostEvents()
    : queue_(checkedDescriptor(epoll_create1(EPOLL_CLOEXEC))),
      read_(checkedDescriptor(epoll_create1(EPOLL_CLOEXEC))),
      write_(checkedDescriptor(epoll_create1(EPOLL_CLOEXEC))),
      wake_(checkedDescriptor(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK))),
      timer_(checkedDescriptor(timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)))
{
    // Separate epoll instances let each direction disarm independently.
    // A socket close removes both registrations without retaining any alias.
    for (int descriptor : {read_.get(), write_.get(), wake_.get(), timer_.get()}) {
        epoll_event event{};
        event.events = EPOLLIN;
        if (control(queue_.get(), EPOLL_CTL_ADD, descriptor, &event) < 0)
            throw std::system_error(errno, std::generic_category(), "registering a vsock readiness source");
    }
}

void HostEvents::trigger() noexcept
{
    const std::uint64_t one = 1;
    ssize_t result;
    do {
        result = ::write(wake_.get(), &one, sizeof(one));
    } while (result < 0 && errno == EINTR);
}

void HostEvents::change(int queue, int descriptor, std::uint64_t id, std::uint32_t events, bool enabled)
{
    epoll_event event{};
    event.events = events | EPOLLONESHOT;
    event.data.u64 = id;
    int result;
    if (enabled) {
        result = control(queue, EPOLL_CTL_MOD, descriptor, &event);
        if (result < 0 && errno == ENOENT)
            result = control(queue, EPOLL_CTL_ADD, descriptor, &event);
    } else {
        result = control(queue, EPOLL_CTL_DEL, descriptor, nullptr);
        if (result < 0 && (errno == ENOENT || errno == EBADF))
            return;
    }
    if (result < 0)
        throw std::system_error(errno, std::generic_category(), "changing a vsock socket watch");
}

void HostEvents::watch(int descriptor, std::uint64_t id)
{
    setReadEnabled(descriptor, id, false);
    setWriteEnabled(descriptor, id, false);
}

void HostEvents::setReadEnabled(int descriptor, std::uint64_t id, bool enabled)
{
    change(read_.get(), descriptor, id, EPOLLIN | EPOLLRDHUP, enabled);
}

void HostEvents::setWriteEnabled(int descriptor, std::uint64_t id, bool enabled)
{
    change(write_.get(), descriptor, id, EPOLLOUT, enabled);
}

bool HostEvents::armDrainTimer() noexcept
{
    itimerspec schedule{};
    if (!drainTimers_.empty()) {
        const auto first = std::min_element(drainTimers_.begin(), drainTimers_.end(),
            [](const auto& left, const auto& right) { return left.second < right.second; });
        using namespace std::chrono;
        const auto wait = std::max(nanoseconds{1},
            duration_cast<nanoseconds>(first->second - steady_clock::now()));
        const auto secondsPart = duration_cast<seconds>(wait);
        schedule.it_value.tv_sec = static_cast<time_t>(secondsPart.count());
        schedule.it_value.tv_nsec = static_cast<long>((wait - secondsPart).count());
    }
    int result;
    do {
        result = timerfd_settime(timer_.get(), 0, &schedule, nullptr);
    } while (result < 0 && errno == EINTR);
    return result == 0;
}

void HostEvents::startDrainTimer(std::uint64_t id, std::chrono::milliseconds delay)
{
    drainTimers_.insert_or_assign(id, std::chrono::steady_clock::now() + delay);
    if (!armDrainTimer())
        throw std::system_error(errno, std::generic_category(), "arming a vsock drain timer");
}

void HostEvents::cancelDrainTimer(std::uint64_t id) noexcept
{
    if (drainTimers_.erase(id))
        (void)armDrainTimer();
}

void HostEvents::collectReady(int queue, Kind kind, std::vector<Event>& events)
{
    std::array<epoll_event, 64> ready{};
    for (;;) {
        const int count = epoll_wait(queue, ready.data(), ready.size(), 0);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::generic_category(), "reading vsock socket readiness");
        }
        for (int index = 0; index < count; ++index)
            events.push_back({kind, ready[index].data.u64});
        if (count < static_cast<int>(ready.size()))
            return;
    }
}

void HostEvents::collect(std::vector<Event>& events)
{
    if (consumeCounter(wake_.get()))
        events.push_back({Kind::wake, 0});
    if (consumeCounter(timer_.get())) {
        const auto now = std::chrono::steady_clock::now();
        for (auto timer = drainTimers_.begin(); timer != drainTimers_.end();) {
            if (timer->second <= now)
                timer = drainTimers_.erase(timer);
            else
                ++timer;
        }
        if (!armDrainTimer())
            throw std::system_error(errno, std::generic_category(), "rearming the vsock drain timer");
        events.push_back({Kind::wake, 0});
    }
    collectReady(read_.get(), Kind::readable, events);
    collectReady(write_.get(), Kind::writable, events);
}

} // namespace uml::vsock
