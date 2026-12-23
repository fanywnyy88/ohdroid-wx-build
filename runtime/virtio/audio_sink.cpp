// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_sink.hpp"
#include "release_deferral.hpp"

#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <ohaudio/native_audiostream_base.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <new>
#include <span>

namespace uml::ohos {
namespace {

using uml::audio::PlaybackCompletion;
using uml::audio::PlaybackEnqueueResult;
using uml::audio::PlaybackOutcome;
using uml::audio::PlaybackOutput;
using uml::audio::PlaybackParameters;
using uml::audio::ClockTime;
using uml::audio::ReleaseDeferral;

// The guest's ALSA buffer holds at most protocol::maximumPeriods (256)
// periods; the completion ring only has to absorb what the audio thread
// completes between two transport drains.
constexpr std::uint32_t PendingCapacity = 512;
constexpr std::uint32_t CompletionCapacity = 4096;
constexpr std::uint32_t PendingMask = PendingCapacity - 1;
constexpr std::uint32_t CompletionMask = CompletionCapacity - 1;
constexpr std::uint32_t CallbacksPerSecond = 100;
constexpr auto RendererRetry = std::chrono::seconds(1);
constexpr std::size_t MaximumRingBytes = std::size_t {1} << 24;

static_assert((PendingCapacity & PendingMask) == 0);
static_assert((CompletionCapacity & CompletionMask) == 0);

struct PendingPeriod final {
    std::uint64_t requestId {};
    std::uint32_t remaining {};
};

struct Completion final {
    std::uint64_t requestId {};
    std::uint32_t latencyBytes {};
    PlaybackOutcome outcome {PlaybackOutcome::played};
};

class OhosPlaybackSink final : public uml::audio::PlaybackSink, private ReleaseDeferral::Effects {
public:
    OhosPlaybackSink(std::shared_ptr<OhosAudioClock> clock, PlaybackOutput output)
        : clock_(std::move(clock)), output_(output)
    {
    }

    ~OhosPlaybackSink() override { destroyRenderer(); }

    [[nodiscard]] bool configure(const PlaybackParameters& parameters) override
    {
        if (parameters.channels == 0 || parameters.bytesPerSample != 2 ||
            parameters.sampleRate == 0 || parameters.periodBytes == 0)
            return false;
        std::size_t capacity = 1;
        const std::size_t wanted =
            static_cast<std::size_t>(parameters.bufferBytes) + parameters.periodBytes;
        while (capacity < wanted) {
            if (capacity > MaximumRingBytes)
                return false;
            capacity <<= 1;
        }
        std::unique_ptr<std::uint8_t[]> replacement;
        try {
            replacement = std::make_unique<std::uint8_t[]>(capacity);
        } catch (const std::bad_alloc&) {
            return false;
        }
        const bool reuseRenderer = release_.pending() && !running_ &&
            parameters_.channels == parameters.channels && parameters_.sampleRate == parameters.sampleRate;
        if (!reuseRenderer)
            destroyRenderer();
        ring_ = std::move(replacement);
        capacity_ = capacity;
        mask_ = capacity - 1;
        parameters_ = parameters;
        write_.store(0, std::memory_order_relaxed);
        read_.store(0, std::memory_order_relaxed);
        pendingHead_.store(0, std::memory_order_relaxed);
        pendingTail_.store(0, std::memory_order_relaxed);
        completionHead_.store(0, std::memory_order_relaxed);
        completionTail_.store(0, std::memory_order_relaxed);
        discarded_.clear();
        running_ = false;
        systemPaused_ = false;
        shouldRun_ = false;
        latencyBytes_.store(0, std::memory_order_relaxed);
        return true;
    }

    [[nodiscard]] bool prepare() override
    {
        release_.prepared(clock_->now(), systemPaused_, *this);
        if (renderer_)
            return true;
        if (!createRenderer())
            retryAt_ = clock_->now() + RendererRetry;
        return true;
    }

    [[nodiscard]] bool start() override
    {
        // A start the output cannot serve keeps the guest's clock running:
        // the sink reports every period as discarded, and the device paces
        // them on its own clock instead of failing PCM_START.
        release_.look(clock_->now(), systemPaused_, *this);
        if (release_.started())
            clock_->wakeOutputAt(output_, {});
        shouldRun_ = true;
        tryStart();
        if (!running_)
            discardQueued();
        return true;
    }

    void stop() noexcept override
    {
        shouldRun_ = false;
        pauseRenderer();
        discardQueued();
    }

    void release() noexcept override
    {
        shouldRun_ = false;
        pauseRenderer();
        discardQueued();
        release_.released(clock_->now(), !renderer_ || !played_ || systemPaused_, *this);
        if (release_.pending())
            clock_->wakeOutputAt(output_, release_.deadline());
    }

    void reset() noexcept override
    {
        // The transport drops every deferred request on a reset; reporting
        // completions for them would name requests it no longer remembers.
        shouldRun_ = false;
        systemPaused_ = false;
        pauseRenderer();
        destroyRenderer();
        pendingHead_.store(0, std::memory_order_relaxed);
        pendingTail_.store(0, std::memory_order_relaxed);
        completionHead_.store(0, std::memory_order_relaxed);
        completionTail_.store(0, std::memory_order_relaxed);
        discarded_.clear();
        const std::uint64_t write = write_.load(std::memory_order_acquire);
        write_.store(write, std::memory_order_relaxed);
        read_.store(write, std::memory_order_release);
    }

    [[nodiscard]] PlaybackEnqueueResult enqueue(
        std::uint64_t requestId, std::span<const std::uint8_t> pcm) override
    {
        // The guest can queue playback periods while the stream is prepared.
        // Keep them for the renderer's first write callback when START arrives.
        if ((shouldRun_ && !running_) || !ring_ || pcm.empty())
            return PlaybackEnqueueResult::discarded;
        if (pcm.size() > capacity_)
            return PlaybackEnqueueResult::failed;
        const std::uint64_t write = write_.load(std::memory_order_relaxed);
        const std::uint64_t read = read_.load(std::memory_order_acquire);
        const std::size_t used = static_cast<std::size_t>(write - read);
        if (capacity_ - used < pcm.size())
            return PlaybackEnqueueResult::retry;
        const std::uint32_t tail = pendingTail_.load(std::memory_order_relaxed);
        const std::uint32_t head = pendingHead_.load(std::memory_order_acquire);
        if (tail - head >= PendingCapacity)
            return PlaybackEnqueueResult::retry;
        const std::size_t offset = static_cast<std::size_t>(write & mask_);
        const std::size_t first = std::min(pcm.size(), capacity_ - offset);
        std::memcpy(ring_.get() + offset, pcm.data(), first);
        if (pcm.size() > first)
            std::memcpy(ring_.get(), pcm.data() + first, pcm.size() - first);
        pending_[tail & PendingMask] = PendingPeriod {
            .requestId = requestId,
            .remaining = static_cast<std::uint32_t>(pcm.size()),
        };
        // The pending entry is published before the bytes it accounts for:
        // the consumer's acquire load of write_ makes it visible.
        pendingTail_.store(tail + 1, std::memory_order_release);
        write_.store(write + pcm.size(), std::memory_order_release);
        return PlaybackEnqueueResult::accepted;
    }

    void handleEvents() override
    {
        if (errorRequested_.exchange(false, std::memory_order_acq_rel)) {
            destroyRenderer();
            discardQueued();
            retryAt_ = clock_->now() + RendererRetry;
        }
        if (pauseRequested_.exchange(false, std::memory_order_acq_rel)) {
            systemPaused_ = true;
            pauseRenderer();
            discardQueued();
        }
        release_.look(clock_->now(), systemPaused_, *this);
        if (resumeRequested_.exchange(false, std::memory_order_acq_rel)) {
            systemPaused_ = false;
            tryStart();
        }
        if (shouldRun_ && !running_ && !systemPaused_ && clock_->now() >= retryAt_)
            tryStart();
    }

    [[nodiscard]] bool reserve(std::size_t periods) override { return periods == 0; }

    [[nodiscard]] std::uint32_t outputLatencyBytes() const noexcept override
    {
        return latencyBytes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool takeCompletion(PlaybackCompletion& completion) override
    {
        if (!discarded_.empty()) {
            completion = PlaybackCompletion {
                .requestId = discarded_.front(),
                .latencyBytes = 0,
                .outcome = PlaybackOutcome::discarded,
            };
            discarded_.pop_front();
            return true;
        }
        const std::uint32_t head = completionHead_.load(std::memory_order_relaxed);
        const std::uint32_t tail = completionTail_.load(std::memory_order_acquire);
        if (head == tail)
            return false;
        completion = PlaybackCompletion {
            .requestId = completions_[head & CompletionMask].requestId,
            .latencyBytes = completions_[head & CompletionMask].latencyBytes,
            .outcome = completions_[head & CompletionMask].outcome,
        };
        completionHead_.store(head + 1, std::memory_order_release);
        return true;
    }

private:
    static OH_AudioData_Callback_Result writeCallback(
        OH_AudioRenderer*, void* userData, void* audioData, int32_t audioDataSize)
    {
        auto* sink = static_cast<OhosPlaybackSink*>(userData);
        if (audioDataSize > 0)
            sink->writeData(static_cast<std::uint8_t*>(audioData),
                static_cast<std::size_t>(audioDataSize));
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }

    static void interruptCallback(OH_AudioRenderer*, void* userData,
        OH_AudioInterrupt_ForceType, OH_AudioInterrupt_Hint hint)
    {
        static_cast<OhosPlaybackSink*>(userData)->interrupt(hint);
    }

    static void errorCallback(OH_AudioRenderer*, void* userData, OH_AudioStream_Result)
    {
        auto* sink = static_cast<OhosPlaybackSink*>(userData);
        sink->errorRequested_.store(true, std::memory_order_release);
        sink->clock_->notify();
    }

    // Runs on the OHAudio callback thread: no allocation, no lock, no log.
    void writeData(std::uint8_t* output, std::size_t size) noexcept
    {
        const std::uint64_t read = read_.load(std::memory_order_relaxed);
        const std::uint64_t write = write_.load(std::memory_order_acquire);
        const std::size_t available = static_cast<std::size_t>(write - read);
        const std::size_t taken = std::min(available, size);
        if (taken != 0) {
            const std::size_t offset = static_cast<std::size_t>(read & mask_);
            const std::size_t first = std::min(taken, capacity_ - offset);
            std::memcpy(output, ring_.get() + offset, first);
            if (taken > first)
                std::memcpy(output + first, ring_.get(), taken - first);
        }
        if (taken < size)
            std::memset(output + taken, 0, size - taken);
        read_.store(read + taken, std::memory_order_release);

        std::size_t consumed = taken;
        std::uint32_t head = pendingHead_.load(std::memory_order_relaxed);
        const std::uint32_t tail = pendingTail_.load(std::memory_order_acquire);
        bool completed = false;
        while (consumed != 0 && head != tail) {
            PendingPeriod& period = pending_[head & PendingMask];
            const std::size_t step = std::min<std::size_t>(period.remaining, consumed);
            period.remaining -= static_cast<std::uint32_t>(step);
            consumed -= step;
            if (period.remaining == 0) {
                completed |= pushCompletion(
                    period.requestId, latencyBytes_.load(std::memory_order_relaxed));
                ++head;
            }
        }
        pendingHead_.store(head, std::memory_order_release);
        if (completed)
            clock_->notify();
    }

    [[nodiscard]] bool pushCompletion(
        std::uint64_t requestId, std::uint32_t latencyBytes) noexcept
    {
        const std::uint32_t tail = completionTail_.load(std::memory_order_relaxed);
        const std::uint32_t head = completionHead_.load(std::memory_order_acquire);
        if (tail - head >= CompletionCapacity)
            return false;
        completions_[tail & CompletionMask] = Completion {
            .requestId = requestId,
            .latencyBytes = latencyBytes,
            .outcome = PlaybackOutcome::played,
        };
        completionTail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    void interrupt(OH_AudioInterrupt_Hint hint) noexcept
    {
        switch (hint) {
        case AUDIOSTREAM_INTERRUPT_HINT_PAUSE:
        case AUDIOSTREAM_INTERRUPT_HINT_STOP:
            pauseRequested_.store(true, std::memory_order_release);
            break;
        case AUDIOSTREAM_INTERRUPT_HINT_RESUME:
            resumeRequested_.store(true, std::memory_order_release);
            break;
        default:
            break;
        }
        clock_->notify();
    }

    [[nodiscard]] bool createRenderer()
    {
        if (!ring_)
            return false;
        OH_AudioStreamBuilder* builder = nullptr;
        if (OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER) != AUDIOSTREAM_SUCCESS)
            return false;
        OH_AudioStream_Result result = AUDIOSTREAM_SUCCESS;
        result = OH_AudioStreamBuilder_SetSamplingRate(
            builder, static_cast<std::int32_t>(parameters_.sampleRate));
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetChannelCount(builder, parameters_.channels);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_MUSIC);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_NORMAL);
        if (result == AUDIOSTREAM_SUCCESS) {
            // The default OHAudio callback can read more than the guest's
            // entire PCM buffer. Request a 10 ms block so the guest can
            // replenish its periods between callbacks.
            const auto frames = std::max(1U, parameters_.sampleRate / CallbacksPerSecond);
            (void)OH_AudioStreamBuilder_SetFrameSizeInCallback(
                builder, static_cast<std::int32_t>(frames));
        }
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetRendererWriteDataCallback(
                builder, &OhosPlaybackSink::writeCallback, this);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetRendererInterruptCallback(
                builder, &OhosPlaybackSink::interruptCallback, this);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_SetRendererErrorCallback(
                builder, &OhosPlaybackSink::errorCallback, this);
        if (result == AUDIOSTREAM_SUCCESS)
            result = OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer_);
        OH_AudioStreamBuilder_Destroy(builder);
        if (result != AUDIOSTREAM_SUCCESS)
            renderer_ = nullptr;
        return renderer_ != nullptr;
    }

    void destroyRenderer() noexcept
    {
        if (release_.started())
            clock_->wakeOutputAt(output_, {});
        played_ = false;
        if (!renderer_)
            return;
        (void)OH_AudioRenderer_Stop(renderer_);
        (void)OH_AudioRenderer_Release(renderer_);
        renderer_ = nullptr;
        running_ = false;
    }

    void pauseRenderer() noexcept
    {
        if (renderer_ && running_) {
            // Pause returns after the write callback has stopped, so the
            // ring and the pending periods below are no longer in use.
            if (OH_AudioRenderer_Pause(renderer_) == AUDIOSTREAM_SUCCESS)
                running_ = false;
            else
                destroyRenderer();
        }
    }

    void pauseEngine() noexcept override { pauseRenderer(); }

    void giveSessionBack() noexcept override
    {
        clock_->wakeOutputAt(output_, {});
        destroyRenderer();
    }

    void tryStart()
    {
        if (!shouldRun_ || systemPaused_)
            return;
        if (!renderer_ && !createRenderer()) {
            retryAt_ = clock_->now() + RendererRetry;
            return;
        }
        if (running_)
            return;
        if (OH_AudioRenderer_Start(renderer_) != AUDIOSTREAM_SUCCESS) {
            destroyRenderer();
            retryAt_ = clock_->now() + RendererRetry;
            return;
        }
        running_ = true;
        played_ = true;
        updateLatency();
    }

    void updateLatency() noexcept
    {
        if (!renderer_) {
            latencyBytes_.store(0, std::memory_order_relaxed);
            return;
        }
        std::int32_t milliseconds = 0;
        if (OH_AudioRenderer_GetLatency(
                renderer_, AUDIOSTREAM_LATENCY_TYPE_ALL, &milliseconds) != AUDIOSTREAM_SUCCESS ||
            milliseconds <= 0) {
            latencyBytes_.store(0, std::memory_order_relaxed);
            return;
        }
        const std::uint64_t frames =
            static_cast<std::uint64_t>(milliseconds) * parameters_.sampleRate / 1000;
        const std::uint64_t bytes =
            frames * parameters_.channels * parameters_.bytesPerSample;
        latencyBytes_.store(static_cast<std::uint32_t>(
                                std::min<std::uint64_t>(bytes,
                                    std::numeric_limits<std::uint32_t>::max())),
            std::memory_order_relaxed);
    }

    void discardQueued()
    {
        // Only the transport worker calls this, after the renderer has been
        // paused: the write callback is no longer consuming the ring.
        std::uint32_t head = pendingHead_.load(std::memory_order_acquire);
        const std::uint32_t tail = pendingTail_.load(std::memory_order_acquire);
        while (head != tail) {
            discarded_.push_back(pending_[head & PendingMask].requestId);
            ++head;
        }
        pendingHead_.store(head, std::memory_order_relaxed);
        pendingTail_.store(head, std::memory_order_release);
        const std::uint64_t write = write_.load(std::memory_order_acquire);
        read_.store(write, std::memory_order_release);
    }

    std::shared_ptr<OhosAudioClock> clock_;
    PlaybackOutput output_;
    ReleaseDeferral release_;
    PlaybackParameters parameters_ {};
    std::unique_ptr<std::uint8_t[]> ring_;
    std::size_t capacity_ {};
    std::size_t mask_ {};
    std::atomic<std::uint64_t> write_ {0};
    std::atomic<std::uint64_t> read_ {0};
    std::array<PendingPeriod, PendingCapacity> pending_ {};
    std::atomic<std::uint32_t> pendingHead_ {0};
    std::atomic<std::uint32_t> pendingTail_ {0};
    std::array<Completion, CompletionCapacity> completions_ {};
    std::atomic<std::uint32_t> completionHead_ {0};
    std::atomic<std::uint32_t> completionTail_ {0};
    std::atomic<std::uint32_t> latencyBytes_ {0};
    std::atomic_bool pauseRequested_ {false};
    std::atomic_bool resumeRequested_ {false};
    std::atomic_bool errorRequested_ {false};
    std::deque<std::uint64_t> discarded_;
    OH_AudioRenderer* renderer_ {nullptr};
    bool running_ {};
    bool played_ {};
    bool systemPaused_ {};
    bool shouldRun_ {};
    ClockTime retryAt_ {};
};

} // namespace

std::unique_ptr<uml::audio::PlaybackSink> makeOhosPlaybackSink(
    std::shared_ptr<OhosAudioClock> clock, PlaybackOutput output)
{
    return std::make_unique<OhosPlaybackSink>(std::move(clock), output);
}

} // namespace uml::ohos
