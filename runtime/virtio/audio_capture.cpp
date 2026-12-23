// SPDX-License-Identifier: GPL-2.0-or-later
// The guest's microphone: the OHOS audio capturer for the Virtio sound
// capture stream. The capturer's callback is the only producer and the
// transport worker the only consumer, so a bounded lock-free ring carries the
// audio between them. A capturer that cannot start (no microphone, no
// permission, the device switched off) delivers nothing and the guest
// records zeros, as the capture contract says.
#include "audio.hpp"

#include "capture_source.hpp"

#include <ohaudio/native_audiocapturer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audiostream_base.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>

namespace uml::ohos {
namespace {

// Single producer (the capturer's callback) and single consumer (the
// transport worker): 64 KiB of captured audio, enough for several periods.
constexpr std::size_t RingBytes = 64 * 1024;

class ByteRing {
public:
    void write(const std::uint8_t *data, std::size_t size) noexcept
    {
        std::size_t end = head_.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        for (std::size_t index = 0; index < size; ++index) {
            if (end - tail >= RingBytes)
                break; // The consumer is behind: the rest of this callback is dropped.
            bytes_[end % RingBytes] = data[index];
            ++end;
        }
        head_.store(end, std::memory_order_release);
    }

    std::size_t read(std::span<std::uint8_t> pcm) noexcept
    {
        std::size_t end = tail_.load(std::memory_order_relaxed);
        const std::size_t head = head_.load(std::memory_order_acquire);
        std::size_t count = 0;
        while (count < pcm.size() && end != head) {
            pcm[count++] = bytes_[end % RingBytes];
            ++end;
        }
        tail_.store(end, std::memory_order_release);
        return count;
    }

    void clear() noexcept
    {
        const std::size_t head = head_.load(std::memory_order_acquire);
        tail_.store(head, std::memory_order_release);
    }

private:
    std::uint8_t bytes_[RingBytes] {};
    std::atomic<std::size_t> head_ {0};
    std::atomic<std::size_t> tail_ {0};
};

class OhosCaptureSource final : public uml::audio::CaptureSource {
public:
    void configure(const uml::audio::CaptureParameters &parameters) noexcept override
    {
        parameters_ = parameters;
    }

    void prepare() noexcept override {}

    void start() noexcept override
    {
        if (capturer_ != nullptr) {
            (void)OH_AudioCapturer_Start(capturer_);
            return;
        }
        if (parameters_.channels == 0 || parameters_.sampleRate == 0)
            return;
        OH_AudioStreamBuilder *builder = nullptr;
        if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_CAPTURER) != AUDIOSTREAM_SUCCESS)
            return;
        OH_AudioStream_Result result = OH_AudioStreamBuilder_SetSamplingRate(builder,
            static_cast<int32_t>(parameters_.sampleRate));
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetChannelCount(builder, parameters_.channels);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetCapturerInfo(builder, AUDIOSTREAM_SOURCE_TYPE_MIC);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetCapturerReadDataCallback(builder, OnRead, this);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_GenerateCapturer(builder, &capturer_);
        OH_AudioStreamBuilder_Destroy(builder);
        if (result != AUDIOSTREAM_SUCCESS)
            capturer_ = nullptr;
        if (capturer_ != nullptr)
            (void)OH_AudioCapturer_Start(capturer_);
    }

    void stop() noexcept override
    {
        ring_.clear();
        if (capturer_ == nullptr)
            return;
        (void)OH_AudioCapturer_Stop(capturer_);
    }

    void release() noexcept override
    {
        stop();
        if (capturer_ != nullptr) {
            (void)OH_AudioCapturer_Release(capturer_);
            capturer_ = nullptr;
        }
        ring_.clear();
    }

    void reset() noexcept override { release(); }

    [[nodiscard]] std::size_t read(std::span<std::uint8_t> pcm) noexcept override
    {
        return ring_.read(pcm);
    }

private:
    static void OnRead(OH_AudioCapturer *, void *userData, void *audioData,
        int32_t audioDataSize)
    {
        auto *self = static_cast<OhosCaptureSource *>(userData);
        if (audioData != nullptr && audioDataSize > 0)
            self->ring_.write(static_cast<const std::uint8_t *>(audioData),
                static_cast<std::size_t>(audioDataSize));
    }

    uml::audio::CaptureParameters parameters_ {};
    ByteRing ring_;
    OH_AudioCapturer *capturer_ {nullptr};
};

} // namespace

std::unique_ptr<uml::audio::CaptureSource> makeOhosCaptureSource()
{
    return std::make_unique<OhosCaptureSource>();
}

} // namespace uml::ohos
