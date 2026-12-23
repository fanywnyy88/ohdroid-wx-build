// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio.hpp"

#include "audio_clock.hpp"
#include "audio_sink.hpp"
#include "capture_source.hpp"
#include "virtio_sound_device.hpp"
#include <cstdlib>
#include <memory>
#include <string_view>
#include <utility>

namespace uml::ohos {

std::unique_ptr<uml::virtio::VhostUserDevice> makeVirtioSound()
{
    auto clock = makeOhosPeriodClock();
    auto sink = makeOhosPlaybackSink(clock, uml::audio::PlaybackOutput::first);
    auto secondSink = [clock] { return makeOhosPlaybackSink(clock, uml::audio::PlaybackOutput::second); };
    const char *policy = std::getenv("UML_OHOS_MICROPHONE");
    auto capture = policy != nullptr && std::string_view(policy) == "blocked" ?
        uml::audio::makeSilentCaptureSource() : makeOhosCaptureSource();
    return std::make_unique<uml::audio::VirtioSoundDevice>(
        std::move(sink), std::move(secondSink), std::move(capture), std::move(clock));
}

} // namespace uml::ohos
