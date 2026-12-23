// SPDX-License-Identifier: GPL-2.0-or-later
// Endpoint adapted from Kernarium 1.2 (darwin/device/gnss/endpoint.cpp) for
// OHOS: one epoll descriptor polls an eventfd the host reports through and a
// timerfd for the epoch period, where the original uses one kqueue.
#include "endpoint.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <time.h>

#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace uml::gnss {
namespace {

/* Whether two reports are one measurement of one position. */
[[nodiscard]] bool sameMeasurement(const Fix& a, const Fix& b)
{
    return a.utcNs == b.utcNs && a.latitude == b.latitude &&
        a.longitude == b.longitude && a.approximate == b.approximate &&
        a.horizontalAccuracy == b.horizontalAccuracy;
}

/* A time plus a duration, saturating. */
[[nodiscard]] std::int64_t after(std::int64_t at, std::int64_t duration)
{
    std::int64_t sum {};
    if (__builtin_add_overflow(at, duration, &sum))
        return duration > 0 ? std::numeric_limits<std::int64_t>::max() :
                              std::numeric_limits<std::int64_t>::min();
    return sum;
}

[[nodiscard]] std::int64_t systemUtcNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/* CLOCK_MONOTONIC_RAW counts the time the host sleeps; the standard library's
 * steady clock does not. */
[[nodiscard]] std::int64_t systemMonotonicNs()
{
    timespec now {};
    if (::clock_gettime(CLOCK_MONOTONIC_RAW, &now) != 0)
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    return static_cast<std::int64_t>(now.tv_sec) * 1000000000 + now.tv_nsec;
}

void DrainFd(int descriptor)
{
    std::uint64_t value {};
    ssize_t count;
    do {
        count = ::read(descriptor, &value, sizeof(value));
    } while (count < 0 && errno == EINTR);
}

} // namespace

Endpoint::Endpoint(std::unique_ptr<FixSource> source, Clocks clocks)
    : queue_(::epoll_create1(EPOLL_CLOEXEC))
    , report_(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK))
    , timer_(::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK))
    , clocks_(std::move(clocks))
    , source_(std::move(source))
{
    if (!clocks_.utcNs)
        clocks_.utcNs = systemUtcNs;
    if (!clocks_.monotonicNs)
        clocks_.monotonicNs = systemMonotonicNs;
    if (queue_.get() < 0 || report_.get() < 0 || timer_.get() < 0)
        throw std::runtime_error("creating the Virtio GNSS event queue failed");
    for (int descriptor : {report_.get(), timer_.get()}) {
        epoll_event event {};
        event.events = EPOLLIN;
        event.data.fd = descriptor;
        if (::epoll_ctl(queue_.get(), EPOLL_CTL_ADD, descriptor, &event) != 0)
            throw std::runtime_error("registering the Virtio GNSS event failed");
    }
}

Endpoint::~Endpoint() = default;

void Endpoint::poke() noexcept
{
    const std::uint64_t one = 1;
    ssize_t result;
    do {
        result = ::write(report_.get(), &one, sizeof(one));
    } while (result < 0 && errno == EINTR);
    /* Nothing to do about a failure: the next timer tick reports the fix. */
}

void Endpoint::report(const Fix& fix)
{
    const auto utc = clocks_.utcNs();
    const auto monotonic = clocks_.monotonicNs();
    {
        std::lock_guard lock(mutex_);
        if (source_ != nullptr)
            return;
        Reported reported {.fix = fix};
        // A measurement cannot lie in the future.
        reported.fix.utcNs = std::min(reported.fix.utcNs, utc);
        if (seen_ && sameMeasurement(seen_->fix, fix)) {
            // The same measurement offered again keeps its instant.
            reported.measuredNs = seen_->measuredNs;
        } else {
            reported.measuredNs =
                after(monotonic, -ageOf(reported.fix.utcNs, utc));
            seen_ = Seen {fix, reported.measuredNs};
        }
        reported_ = reported;
        ++generation_;
    }
    poke();
}

void Endpoint::clear()
{
    {
        std::lock_guard lock(mutex_);
        if (source_ != nullptr)
            return;
        reported_.reset();
        ++withdrawals_;
        ++generation_;
    }
    poke();
}

void Endpoint::setPowerObserver(PowerObserver observer)
{
    bool powered = false;
    PowerObserver notify;
    {
        std::lock_guard lock(mutex_);
        observer_ = std::move(observer);
        powered = powered_;
        notify = observer_;
    }
    if (notify && powered)
        notify(true);
}

void Endpoint::setWakeHook(WakeHook hook)
{
    std::lock_guard lock(mutex_);
    wakeHook_ = std::move(hook);
}

bool Endpoint::powered() const
{
    std::lock_guard lock(mutex_);
    return powered_;
}

bool Endpoint::drain()
{
    bool timerFired = false;
    std::array<epoll_event, 8> ready {};
    for (;;) {
        const int count = ::epoll_wait(queue_.get(), ready.data(),
            static_cast<int>(ready.size()), 0);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            throw std::runtime_error("draining Virtio GNSS events failed");
        }
        for (int index = 0; index < count; ++index) {
            if (ready[static_cast<std::size_t>(index)].data.fd == timer_.get()) {
                std::uint64_t expirations {};
                ssize_t read;
                do {
                    read = ::read(timer_.get(), &expirations, sizeof(expirations));
                } while (read < 0 && errno == EINTR);
                if (read == static_cast<ssize_t>(sizeof(expirations)) && expirations != 0)
                    timerFired = true;
            } else {
                DrainFd(report_.get());
            }
        }
        if (count < static_cast<int>(ready.size()))
            return timerFired;
    }
}

void Endpoint::startTimer(std::chrono::milliseconds period)
{
    itimerspec spec {};
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(period);
    spec.it_interval.tv_sec = seconds.count();
    spec.it_interval.tv_nsec = (period - seconds).count() * 1000000;
    spec.it_value = spec.it_interval;
    if (::timerfd_settime(timer_.get(), 0, &spec, nullptr) != 0)
        throw std::runtime_error("starting the Virtio GNSS timer failed");
}

void Endpoint::stopTimer() noexcept
{
    itimerspec spec {};
    /* Nothing to do about a failure: a disarmed timer reports nothing. */
    (void)::timerfd_settime(timer_.get(), 0, &spec, nullptr);
}

std::uint64_t Endpoint::generation() const
{
    std::lock_guard lock(mutex_);
    return generation_;
}

std::int64_t Endpoint::monotonicNow() const
{
    return clocks_.monotonicNs();
}

Endpoint::Snapshot Endpoint::snapshot(std::int64_t nowUtcNs)
{
    const auto monotonic = clocks_.monotonicNs();
    std::lock_guard lock(mutex_);
    Snapshot snapshot {.withdrawals = withdrawals_, .monotonicNs = monotonic};
    if (source_ != nullptr) {
        if (auto fix = source_->latest(nowUtcNs)) {
            const auto age = ageOf(fix->utcNs, nowUtcNs);
            snapshot.held = Held {*fix, age, holdLimitNs(*fix) - age};
        }
        return snapshot;
    }
    if (!reported_)
        return snapshot;
    // How old it is, by a clock the wall clock's corrections do not reach.
    const auto age = std::max<std::int64_t>(0, monotonic - reported_->measuredNs);
    if (auto fix = heldFix(reported_->fix, age)) {
        snapshot.held = Held {*fix, age, holdLimitNs(reported_->fix) - age};
        return snapshot;
    }
    // Past its limit: retired until the host reports another.
    reported_.reset();
    return snapshot;
}

void Endpoint::setPowered(bool powered, std::int64_t nowUtcNs)
{
    PowerObserver notify;
    {
        std::lock_guard lock(mutex_);
        if (powered_ == powered)
            return;
        powered_ = powered;
        if (!powered && source_ == nullptr) {
            // The session is over, and what the host reported belongs to it:
            // a quick reopen must not be given the position again before the
            // host has said whether it still stands. A report made after this
            // is the next session's.
            reported_.reset();
            ++withdrawals_;
        }
        if (source_ != nullptr)
            source_->powerChanged(powered, nowUtcNs);
        notify = observer_;
    }
    if (notify)
        notify(powered);
}

void Endpoint::requestWake()
{
    WakeHook hook;
    {
        std::lock_guard lock(mutex_);
        hook = wakeHook_;
    }
    if (hook)
        hook();
}

} // namespace uml::gnss
