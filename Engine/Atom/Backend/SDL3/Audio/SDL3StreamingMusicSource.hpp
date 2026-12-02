#ifndef ATOM_SDL3_STREAMING_MUSIC_SOURCE_HPP
#define ATOM_SDL3_STREAMING_MUSIC_SOURCE_HPP

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Audio/AudioSourceRegistry.hpp>
#include <Atom/Backend/Contracts/Audio/IAudioDecoder.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioMix.hpp>

#include <Atom/Build/BackendsExport.hpp>

namespace atom::backend::sdl3 {

class SDL3AudioBackend;

/// Streaming music source that decodes audio on-the-fly via atom::audio::IAudioDecoder.
///
/// Unlike SDL3MusicSource which holds the full decoded PCM in memory,
/// this source owns an opened decoder and uses a fixed-capacity ring buffer
/// to stream chunks from disk during playback.
///
/// Ring buffer: circular buffer with separate read/write cursors, allocated on
/// the first playback (a source may be created for a track that is never
/// played, and must not reserve its buffer in that case).
/// The decode thread fills the buffer, pushes it into this source's converter
/// stream, and the backend's single mix callback pulls it on the audio thread.
/// No audio device is opened per source.
class ATOM_BACKENDS_API SDL3StreamingMusicSource final : public atom::audio::BackendOwnedSource, public SDL3MixSource {
    public:
        SDL3StreamingMusicSource(std::unique_ptr<atom::audio::IAudioDecoder> decoder, const SDL_AudioSpec& spec,
                                 SDL3AudioBackend& backend);
        ~SDL3StreamingMusicSource() override;

        auto Play() -> void override;
        auto Stop() -> void override;
        auto Pause() -> void override;
        [[nodiscard]] auto GetState() const -> atom::audio::AudioSourceState override;
        auto SetVolume(float volume) -> void override;
        [[nodiscard]] auto GetVolume() const -> float override;
        auto SetLooping(bool loop) -> void override;
        [[nodiscard]] auto IsLooping() const -> bool override;
        auto SetPlayingOffset(float seconds) -> bool override;
        [[nodiscard]] auto GetPlayingOffset() const -> float override;
        [[nodiscard]] auto IsSeekable() const -> bool override;
        [[nodiscard]] auto IsFinished() const -> bool override;

        // SDL3MixSource: adds this source's converted block into the mix bus.
        // Runs on the audio thread.
        auto Mix(float* dst, float* temp, int frames) -> void override;
        [[nodiscard]] auto IsPlaying() const -> bool override;

    protected:
        auto ReleaseBackendHandles() -> void override;

    private:
        static constexpr std::size_t ring_buffer_capacity = 4 * 1024 * 1024; // 4 MiB
        // Target ~100 ms of audio per push (same as SDL3MusicSource).
        static constexpr double chunk_duration = 0.1;
        static constexpr double ring_high_water_duration = 1.0;
        static constexpr double sdl_queue_target_duration = 0.2;
        // Minimum buffered data before pushing to SDL (2× chunk size).
        // Debug progress log cadence: one line per ~5 s of audio submitted,
        // regardless of wall-clock timing.
        static constexpr double progress_log_interval_seconds = 5.0;
        // Decode-error policy: instead of dying on the first damaged frame,
        // seek past the broken region and keep playing (players like PotPlayer
        // do the same). Each resync skips resync_skip_seconds of audio; after
        // resync_attempts_limit skips the file is considered too damaged and
        // playback stops with the normal decode-error path.
        static constexpr std::uint32_t resync_attempts_limit = 8;
        static constexpr double resync_skip_seconds = 1.0;

        SDL_AudioStream* stream_ = nullptr;
        SDL_AudioSpec spec_{};
        std::unique_ptr<atom::audio::IAudioDecoder> decoder_;
        SDL3AudioBackend* backend_ = nullptr;

        // Ring buffer: indices increase monotonically; array access uses % capacity.
        std::vector<uint8_t> ring_buffer_;
        std::atomic<std::size_t> read_idx_{0};
        std::atomic<std::size_t> write_idx_{0};

        std::atomic<atom::audio::AudioSourceState> state_{atom::audio::AudioSourceState::Stopped};
        std::atomic<float> volume_{100.0f};
        std::atomic<bool> loop_{false};
        std::atomic<std::uint64_t> frames_submitted_{0};
        // Written only by the decode thread; reset while that thread is joined.
        std::uint64_t progress_logged_frames_ = 0;

        std::thread decode_thread_;
        std::atomic<bool> thread_running_{false};
        std::atomic<bool> eof_{false};
        std::atomic<bool> decode_error_{false};
        // Decode-error resyncs used by the current decoding run. Written only
        // by the decode thread; reset wherever the run restarts.
        std::uint32_t resync_attempts_ = 0;

        // Wakes the decode thread out of its throttle wait so Stop()/Pause()/seek
        // can join it without waiting out a full sleep interval. The producer is
        // otherwise blocked on a sleep, which is exactly the hitch a render-thread
        // Stop/Pause would otherwise incur.
        std::mutex wake_mutex_;
        std::condition_variable wake_cv_;

        // Absolute frame the current decoding run starts at (the last seek
        // target), so GetPlayingOffset() reports the position in the file rather
        // than the position inside the current run.
        std::atomic<std::uint64_t> position_base_frames_{0};
        // True while the decoder sits at a position set by SetPlayingOffset() and
        // the next Play() must not rewind over it.
        std::atomic<bool> decoder_positioned_{false};

        [[nodiscard]] auto ReadableBytes() const -> std::size_t;
        [[nodiscard]] auto WritableBytes() const -> std::size_t;

        auto EnsureStream() -> bool;
        // Allocates the ring buffer on first use. Sources are created for
        // prefetched neighbour tracks that may never be played, so the buffer is
        // not allocated by the constructor.
        auto EnsureRingBuffer() -> bool;
        auto DecodeLoop() -> void;
        // Decode-error recovery: seeks the decoder past the damaged region
        // (bounded by resync_attempts_limit) and keeps the current run going.
        // Falls back to decode_error_ when the limit is exhausted or the
        // decoder cannot seek. Called on the decode thread only.
        auto TryResyncAfterDecodeError() -> void;
        // Stops the producer thread and drops everything buffered, leaving the
        // decoder untouched at its current position.
        auto HaltDecoding() -> void;
        // Starts the producer thread from the decoder's current position.
        // Returns false when the ring buffer could not be allocated.
        auto BeginDecoding() -> bool;
};

} // namespace atom::backend::sdl3

#endif // ATOM_SDL3_STREAMING_MUSIC_SOURCE_HPP
