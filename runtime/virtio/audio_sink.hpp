// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "audio_clock.hpp"

#include <memory>

namespace uml::ohos {

/* The OHOS output: an OHAudio renderer fed from the device's playback
 * periods. `clock` is the device's period clock; the sink signals it from
 * the OHAudio callbacks so completions reach the transport worker. */
std::unique_ptr<uml::audio::PlaybackSink> makeOhosPlaybackSink(
    std::shared_ptr<OhosAudioClock> clock, uml::audio::PlaybackOutput output);

} // namespace uml::ohos
