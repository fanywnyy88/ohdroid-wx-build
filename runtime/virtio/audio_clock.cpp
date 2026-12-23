// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_clock.hpp"

#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <system_error>

namespace uml::ohos {
namespace {

class OhosPeriodClock final : public OhosAudioClock {
public:
    OhosPeriodClock()
    {
        epoll_ = epoll_create1(EPOLL_CLOEXEC);
        wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        timer_ = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        for (auto &timer : outputTimers_)
            timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        for (const int fd : {wake_, timer_, outputTimers_[0], outputTimers_[1]}) {
            epoll_event event {};
            event.events = EPOLLIN;
            event.data.fd = fd;
            if (epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &event) < 0) {
                const int error = errno;
                closeAll();
                throw std::system_error(error, std::generic_category(), "OHOS audio clock descriptor");
            }
        }
    }

    ~OhosPeriodClock() override { closeAll(); }

    [[nodiscard]] uml::audio::ClockTime now() const noexcept override
    {
        return std::chrono::steady_clock::now();
    }

    void wakeAt(uml::audio::ClockTime deadline) noexcept override
    {
        arm(timer_, deadline);
    }

    void cancel() noexcept override
    {
        arm(timer_, {});
    }

    void wakeOutputAt(uml::audio::PlaybackOutput output, uml::audio::ClockTime deadline) noexcept override
    {
        arm(outputTimers_[static_cast<std::size_t>(output)], deadline);
    }

    [[nodiscard]] int descriptor() const noexcept override { return epoll_; }

    void drain() noexcept override
    {
        epoll_event events[4];
        for (;;) {
            const int ready = epoll_wait(epoll_, events, 4, 0);
            if (ready <= 0)
                return;
            for (int index = 0; index < ready; ++index) {
                std::uint64_t value {};
                (void)read(events[index].data.fd, &value, sizeof(value));
            }
        }
    }

    void notify() const noexcept override
    {
        const std::uint64_t one = 1;
        (void)write(wake_, &one, sizeof(one));
    }

private:
    static void arm(int timer, uml::audio::ClockTime deadline) noexcept
    {
        const auto nanoseconds =
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline.time_since_epoch()).count();
        itimerspec specification {};
        if (nanoseconds > 0) {
            specification.it_value.tv_sec = static_cast<time_t>(nanoseconds / 1000000000);
            specification.it_value.tv_nsec = static_cast<long>(nanoseconds % 1000000000);
        }
        (void)timerfd_settime(timer, TFD_TIMER_ABSTIME, &specification, nullptr);
    }

    void closeAll() noexcept
    {
        for (const int timer : outputTimers_) {
            if (timer >= 0)
                close(timer);
        }
        if (timer_ >= 0)
            close(timer_);
        if (wake_ >= 0)
            close(wake_);
        if (epoll_ >= 0)
            close(epoll_);
        timer_ = wake_ = epoll_ = -1;
    }

    int epoll_ {-1};
    int wake_ {-1};
    int timer_ {-1};
    std::array<int, 2> outputTimers_ {-1, -1};
};

} // namespace

std::shared_ptr<OhosAudioClock> makeOhosPeriodClock()
{
    return std::make_shared<OhosPeriodClock>();
}

} // namespace uml::ohos
