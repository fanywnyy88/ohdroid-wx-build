// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "period_clock.hpp"
#include "playback_sink.hpp"

#include <memory>

namespace uml::ohos {

/* The device's time base and single readiness descriptor: an epoll set over
 * an eventfd the sink signals and a timerfd for the deadline the device arms.
 * notify() runs on the OHAudio callback thread and only writes the eventfd. */
class OhosAudioClock : public uml::audio::PeriodClock {
public:
    // Each renderer may retain a paused output briefly after PCM_RELEASE.
    // Its deadline is independent of guest PCM pacing and the other output.
    virtual void wakeOutputAt(uml::audio::PlaybackOutput output, uml::audio::ClockTime deadline) noexcept = 0;
};

std::shared_ptr<OhosAudioClock> makeOhosPeriodClock();

} // namespace uml::ohos
