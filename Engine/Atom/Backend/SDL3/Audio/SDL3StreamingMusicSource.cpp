#include "SDL3StreamingMusicSource.hpp"

#include <algorithm>
#include <chrono>
#include <new>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Audio/IAudioDecoder.hpp>
#include <Atom/Backend/Contracts/Numeric/NumericContract.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioBackend.hpp>
#include <Atom/Core/Concurrency/ThreadRegistry.hpp>
#include <Atom/Core/Log/LogSystem.hpp>

namespace atom::backend::sdl3 {

SDL3StreamingMusicSource::SDL3StreamingMusicSource(std::unique_ptr<atom::audio::IAudioDecoder> decoder,
                                                   const SDL_AudioSpec& spec, SDL3AudioBackend& backend)
    : spec_(spec), decoder_(std::move(decoder)), backend_(&backend) {
    // The ring buffer is allocated lazily by BeginDecoding(): a source that was
    // only opened (the common case for prefetched neighbours of the current
    // track) must not reserve megabytes of PCM it may never decode.
}

SDL3StreamingMusicSource::~SDL3StreamingMusicSource() {
    Detach();
    if (decoder_)
        decoder_->Close();
}

auto SDL3StreamingMusicSource::ReleaseBackendHandles() -> void {
    // Stop the producer, then leave the mix bus before the converter it reads
    // from is destroyed.
    Stop();
    if (backend_ != nullptr) {
        backend_->DetachSource(*this);
        backend_ = nullptr;
    }
    // Releasing the decoder makes every later Play() a no-op, so a detached
    // source cannot reopen a stream on a backend that no longer owns it.
    decoder_.reset();
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    read_idx_ = 0;
    write_idx_ = 0;
    eof_ = false;
    decode_error_ = false;
    // A detached source will never decode again, so return its ring buffer to
    // the allocator instead of pinning it until the source is destroyed.
    if (!ring_buffer_.empty()) {
        ring_buffer_.clear();
        ring_buffer_.shrink_to_fit();
    }
}

auto SDL3StreamingMusicSource::EnsureRingBuffer() -> bool {
    if (!ring_buffer_.empty())
        return true;
    try {
        ring_buffer_.resize(ring_buffer_capacity);
    } catch (const std::bad_alloc&) {
        LOG_ERROR(atom::log::audio::Music, "Failed to allocate the " + std::to_string(ring_buffer_capacity) +
                                               "-byte streaming ring buffer; playback cannot start");
        return false;
    }
    return true;
}

auto SDL3StreamingMusicSource::ReadableBytes() const -> std::size_t {
    return write_idx_.load() - read_idx_.load();
}

auto SDL3StreamingMusicSource::WritableBytes() const -> std::size_t {
    const auto used = ReadableBytes();
    return used < ring_buffer_capacity ? ring_buffer_capacity - used : 0;
}

auto SDL3StreamingMusicSource::EnsureStream() -> bool {
    if (stream_)
        return true;
    if (!decoder_ || !decoder_->IsOpen()) {
        LOG_WARNING(atom::log::audio::Music, "EnsureStream: no valid decoder");
        return false;
    }
    if (backend_ == nullptr) {
        LOG_WARNING(atom::log::audio::Music, "EnsureStream: the backend was already shut down");
        return false;
    }

    // Log source vs mix format at INFO: a mismatch means the converter
    // resamples every block on the audio thread, which is the first thing to
    // correlate when per-track playback cost varies.
    const auto& mix = backend_->MixSpec();
    LOG_INFO(atom::log::backend::Audio::sdl3,
             "Opening streaming converter: source fmt=" + std::to_string(static_cast<int>(spec_.format)) +
                 " freq=" + std::to_string(spec_.freq) + " ch=" + std::to_string(spec_.channels) + "; mix f32 " +
                 std::to_string(mix.freq) + " Hz " + std::to_string(mix.channels) + " ch");

    // Converter only: the backend's single output stream is the device.
    stream_ = SDL_CreateAudioStream(&spec_, &mix);
    if (!stream_) {
        LOG_ERROR(atom::log::backend::Audio::sdl3, "SDL_CreateAudioStream failed: " + std::string(SDL_GetError()));
        return false;
    }
    SDL_SetAudioStreamGain(stream_, volume_.load() / 100.0f);
    if (!backend_->AttachSource(*this)) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
        return false;
    }

    return true;
}

auto SDL3StreamingMusicSource::Mix(float* dst, float* temp, int frames) -> void {
    if (stream_ == nullptr || frames <= 0)
        return;
    if (state_.load() != atom::audio::AudioSourceState::Playing)
        return;
    const int want = frames * mix_bytes_per_frame;
    const int got = SDL_GetAudioStreamData(stream_, temp, want);
    if (got <= 0)
        return;
    const int samples = got / static_cast<int>(sizeof(float));
    for (int i = 0; i < samples; ++i)
        dst[i] += temp[i];
}

auto SDL3StreamingMusicSource::IsPlaying() const -> bool {
    return state_.load() == atom::audio::AudioSourceState::Playing;
}

auto SDL3StreamingMusicSource::Play() -> void {
    if (!decoder_ || !decoder_->IsOpen()) {
        LOG_WARNING(atom::log::audio::Music, "Play() called with no valid decoder");
        return;
    }
    if (!EnsureStream()) {
        LOG_WARNING(atom::log::audio::Music, "Play() aborted: cannot open stream");
        return;
    }

    if (state_.load() == atom::audio::AudioSourceState::Paused) {
        if (!EnsureRingBuffer())
            return;
        state_ = atom::audio::AudioSourceState::Playing;
        if (backend_ != nullptr)
            backend_->WakeForPlayback();
        if (!thread_running_.exchange(true)) {
            if (decode_thread_.joinable())
                decode_thread_.join();
            decode_thread_ = std::thread(&SDL3StreamingMusicSource::DecodeLoop, this);
        }
        return;
    }
    if (state_.load() == atom::audio::AudioSourceState::Playing) {
        LOG_DEBUG(atom::log::audio::Music, "Play() ignored: playback is already running");
        return;
    }

    // A fresh start either honours the position set by SetPlayingOffset() or
    // rewinds to the beginning.
    if (decoder_positioned_.exchange(false)) {
        LOG_DEBUG(atom::log::audio::Music, "Play(): starting from the position set by SetPlayingOffset()");
    } else {
        if (!decoder_->Rewind()) {
            LOG_WARNING(atom::log::audio::Music, "Play(): decoder rewind failed");
        }
        position_base_frames_ = 0;
    }

    if (!BeginDecoding()) {
        LOG_WARNING(atom::log::audio::Music, "Play(): could not start the decode thread");
        return;
    }
    LOG_INFO(atom::log::audio::Music, "Streaming playback started");
}

auto SDL3StreamingMusicSource::HaltDecoding() -> void {
    state_.store(atom::audio::AudioSourceState::Stopped);
    thread_running_ = false;
    // The decode thread may be parked in its throttle wait; wake it so the join
    // below returns immediately instead of blocking the caller for up to a full
    // sleep interval (the cause of a render-thread frame drop on Stop/seek).
    wake_cv_.notify_all();
    if (stream_) {
        SDL_ClearAudioStream(stream_);
    }
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    // Resetting these is only safe once the producer thread is gone.
    read_idx_ = 0;
    write_idx_ = 0;
    frames_submitted_ = 0;
    progress_logged_frames_ = 0;
    resync_attempts_ = 0;
    eof_ = false;
    decode_error_ = false;
    decoder_positioned_ = false;
}

auto SDL3StreamingMusicSource::BeginDecoding() -> bool {
    if (!EnsureRingBuffer())
        return false;
    if (decode_thread_.joinable())
        decode_thread_.join();
    read_idx_ = 0;
    write_idx_ = 0;
    frames_submitted_ = 0;
    progress_logged_frames_ = 0;
    resync_attempts_ = 0;
    eof_ = false;
    decode_error_ = false;
    state_ = atom::audio::AudioSourceState::Playing;
    thread_running_ = true;
    if (backend_ != nullptr)
        backend_->WakeForPlayback();
    decode_thread_ = std::thread(&SDL3StreamingMusicSource::DecodeLoop, this);
    return true;
}

auto SDL3StreamingMusicSource::Stop() -> void {
    if (state_.load() == atom::audio::AudioSourceState::Stopped && !thread_running_.load() &&
        !decode_thread_.joinable() && !decoder_positioned_.load()) {
        LOG_DEBUG(atom::log::audio::Music, "Stop() ignored: playback is already stopped");
        return;
    }
    LOG_DEBUG(atom::log::audio::Music, "Stop requested");
    HaltDecoding();
    position_base_frames_ = 0;
    LOG_INFO(atom::log::audio::Music, "Playback stopped");
}

auto SDL3StreamingMusicSource::Pause() -> void {
    atom::audio::AudioSourceState expected = atom::audio::AudioSourceState::Playing;
    if (!state_.compare_exchange_strong(expected, atom::audio::AudioSourceState::Paused))
        return;
    thread_running_ = false;
    wake_cv_.notify_all();
    // Wait for DecodeLoop to leave before returning. This makes a subsequent
    // Play() deterministic: it can always start a fresh worker for resume.
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    LOG_DEBUG(atom::log::audio::Music, "Playback paused");
}

auto SDL3StreamingMusicSource::GetState() const -> atom::audio::AudioSourceState {
    return state_.load();
}

auto SDL3StreamingMusicSource::SetVolume(float volume) -> void {
    // Numeric contract (ARCH-006): clamped and NaN-free before the gain is set.
    const float clamped = atom::numeric::SanitizeVolume(volume);
    volume_.store(clamped);
    if (stream_) {
        SDL_SetAudioStreamGain(stream_, clamped / 100.0f);
    }
}

auto SDL3StreamingMusicSource::GetVolume() const -> float {
    return volume_.load();
}

auto SDL3StreamingMusicSource::SetLooping(bool loop) -> void {
    loop_.store(loop);
}

auto SDL3StreamingMusicSource::IsLooping() const -> bool {
    return loop_.load();
}

auto SDL3StreamingMusicSource::SetPlayingOffset(const float seconds) -> bool {
    if (!decoder_ || !decoder_->IsOpen())
        return false;
    const auto& info = decoder_->GetInfo();
    if (info.sample_rate == 0)
        return false;

    // Numeric contract (ARCH-006): a NaN/infinite position would make the frame
    // conversion UB.
    float requested = 0.0f;
    if (!atom::numeric::TrySanitizeOffsetSeconds(seconds, requested))
        return false;

    const auto target_frame = static_cast<std::uint64_t>(requested * static_cast<float>(info.sample_rate));

    // "Back to the start" is always available (Rewind); anything else needs a
    // decoder that can jump. Do not pretend to seek when it cannot.
    if (target_frame != 0 && !decoder_->IsSeekable()) {
        LOG_WARNING(atom::log::audio::Music,
                    "SetPlayingOffset(" + std::to_string(seconds) + "s) ignored: the decoder only decodes forward");
        return false;
    }

    const bool was_playing = state_.load() == atom::audio::AudioSourceState::Playing;

    // The decode thread is the only writer of the ring buffer, so it must be gone
    // before the decoder position and the buffers are moved.
    HaltDecoding();

    if (!decoder_->SeekToFrame(target_frame)) {
        LOG_WARNING(atom::log::audio::Music,
                    "SetPlayingOffset(" + std::to_string(seconds) + "s) failed: the decoder rejected the position");
        return false;
    }
    position_base_frames_ = target_frame;

    if (was_playing) {
        if (!EnsureStream()) {
            decoder_positioned_ = true;
            return false;
        }
        if (!BeginDecoding()) {
            LOG_WARNING(atom::log::audio::Music,
                        "SetPlayingOffset: seek applied, but the decode thread could not be restarted");
            decoder_positioned_ = true;
            return false;
        }
    } else {
        // A later Play() must start here instead of rewinding over the seek.
        decoder_positioned_ = true;
    }
    LOG_INFO(atom::log::audio::Music, "Streaming playback seek to " + std::to_string(static_cast<double>(seconds)) +
                                          "s (frame " + std::to_string(target_frame) + ")");
    return true;
}

auto SDL3StreamingMusicSource::IsSeekable() const -> bool {
    return decoder_ && decoder_->IsOpen() && decoder_->IsSeekable();
}

auto SDL3StreamingMusicSource::GetPlayingOffset() const -> float {
    if (!decoder_)
        return 0.0f;
    const auto& info = decoder_->GetInfo();
    if (info.sample_rate == 0)
        return 0.0f;
    const auto bytes_per_frame = SDL_AUDIO_BYTESIZE(spec_.format) * spec_.channels;
    auto played_frames = frames_submitted_.load();
    if (stream_ && bytes_per_frame > 0) {
        const int queued = SDL_GetAudioStreamQueued(stream_);
        if (queued > 0) {
            const auto queued_frames = static_cast<std::uint64_t>(queued) / bytes_per_frame;
            played_frames = queued_frames < played_frames ? played_frames - queued_frames : 0;
        }
    }
    // The current run starts at position_base_frames_ (0 unless a seek moved it),
    // so the reported offset is absolute inside the track.
    const auto absolute_frames = position_base_frames_.load() + played_frames;
    return static_cast<float>(absolute_frames) / static_cast<float>(info.sample_rate);
}

auto SDL3StreamingMusicSource::IsFinished() const -> bool {
    // EOF is distinct from Stop(): Stop() only changes the source state, while
    // natural completion leaves eof_ set after both the ring buffer and SDL's
    // device queue have drained. Decode failures are not reported as EOF.
    return eof_.load() && !decode_error_.load() && state_.load() == atom::audio::AudioSourceState::Stopped &&
           ReadableBytes() == 0;
}

auto SDL3StreamingMusicSource::TryResyncAfterDecodeError() -> void {
    const auto& info = decoder_->GetInfo();
    const auto bytes_per_frame = SDL_AUDIO_BYTESIZE(spec_.format) * spec_.channels;
    // The failure happened somewhere between the last frame handed to SDL and
    // the tail still sitting in the ring buffer: everything in the buffer was
    // decoded before the error, so the bad frame is right after it.
    const auto buffered_frames = bytes_per_frame > 0 ? ReadableBytes() / bytes_per_frame : 0;
    const auto error_frame = position_base_frames_.load() + frames_submitted_.load() + buffered_frames;
    const auto target =
        error_frame + static_cast<std::uint64_t>(resync_skip_seconds * static_cast<double>(info.sample_rate));

    if (resync_attempts_ >= resync_attempts_limit || info.sample_rate == 0 || !decoder_->IsSeekable() ||
        !decoder_->SeekToFrame(target)) {
        decode_error_ = true;
        return;
    }

    ++resync_attempts_;
    // The decode thread is the only ring-buffer writer, so dropping the
    // buffered pre-error bytes here is safe. frames_submitted_ restarts from
    // the new base so GetPlayingOffset() keeps reporting an absolute position
    // (small drift while SDL drains its pre-resync queue is acceptable).
    read_idx_ = 0;
    write_idx_ = 0;
    frames_submitted_ = 0;
    progress_logged_frames_ = 0;
    position_base_frames_ = target;
    eof_ = false;
    LOG_WARNING(atom::log::audio::Music, "Decode error at frame " + std::to_string(error_frame) +
                                             "; resynced to frame " + std::to_string(target) + " (attempt " +
                                             std::to_string(resync_attempts_) + "/" +
                                             std::to_string(resync_attempts_limit) + ")");
}

auto SDL3StreamingMusicSource::DecodeLoop() -> void {
    atom::concurrency::ThreadRegistry::ScopedRegistration registration{"AudioDecode"};

    const auto bytes_per_frame = SDL_AUDIO_BYTESIZE(spec_.format) * spec_.channels;
    const auto chunk_frames = static_cast<std::size_t>(spec_.freq * chunk_duration);
    const std::size_t stream_chunk =
        std::clamp(chunk_frames * bytes_per_frame, std::size_t{4096}, std::size_t{1048576});
    const auto bytes_per_second = static_cast<std::size_t>(spec_.freq) * bytes_per_frame;
    const auto watermark =
        std::min(ring_buffer_capacity, static_cast<std::size_t>(bytes_per_second * ring_high_water_duration));
    const auto sdl_queue_target =
        std::max(stream_chunk, static_cast<std::size_t>(bytes_per_second * sdl_queue_target_duration));
    const auto progress_interval_frames = static_cast<std::uint64_t>(spec_.freq * progress_log_interval_seconds);

    LOG_DEBUG(atom::log::backend::Audio::sdl3, "DecodeLoop (streaming) started: chunk=" + std::to_string(stream_chunk) +
                                                   " watermark=" + std::to_string(watermark) +
                                                   " loop=" + std::to_string(loop_.load()));

    while (thread_running_.load() && state_.load() == atom::audio::AudioSourceState::Playing) {

        // Phase 1: decode data into ring buffer (producer)
        if (!eof_.load() && !decode_error_.load() && ReadableBytes() < watermark) {
            const auto writable = WritableBytes();
            if (writable >= stream_chunk) {
                const auto wi = write_idx_.load();
                auto* dst = ring_buffer_.data() + (wi % ring_buffer_capacity);
                const auto contiguous = ring_buffer_capacity - (wi % ring_buffer_capacity);
                const auto to_decode = std::min({writable, contiguous, stream_chunk});

                const auto decoded = decoder_->DecodeChunk(dst, static_cast<std::uint32_t>(to_decode));
                if (decoded > 0) {
                    write_idx_.store(wi + decoded);
                } else {
                    // 0 bytes returned = EOF or error
                    if (!decoder_->IsOpen()) {
                        decode_error_ = true;
                        LOG_ERROR(atom::log::backend::Audio::sdl3, "Decoder error in DecodeLoop");
                    } else if (decoder_->HasDecodeError()) {
                        TryResyncAfterDecodeError();
                    } else {
                        eof_ = true;
                        LOG_DEBUG(atom::log::backend::Audio::sdl3, "Decoder EOF reached");
                        // SDL queues input bytes separately from converted
                        // output. Flush the converter so its final resampler
                        // tail becomes available and EOF can reach Stopped.
                        if (stream_ && !SDL_FlushAudioStream(stream_)) {
                            decode_error_ = true;
                            LOG_ERROR(atom::log::backend::Audio::sdl3,
                                      "SDL_FlushAudioStream failed: " + std::string(SDL_GetError()));
                        }
                    }
                }
            }
        }

        // Phase 2: push data from ring buffer to SDL stream (consumer)
        const auto readable = ReadableBytes();
        const int queued_result = SDL_GetAudioStreamQueued(stream_);
        if (queued_result < 0) {
            decode_error_ = true;
            LOG_ERROR(atom::log::backend::Audio::sdl3,
                      "SDL_GetAudioStreamQueued failed: " + std::string(SDL_GetError()));
        }
        const auto queued = queued_result > 0 ? static_cast<std::size_t>(queued_result) : 0;
        if (readable > 0 && queued < sdl_queue_target) {
            const auto ri = read_idx_.load();
            auto* src = ring_buffer_.data() + (ri % ring_buffer_capacity);
            const auto contiguous = ring_buffer_capacity - (ri % ring_buffer_capacity);
            auto to_push = std::min({readable, contiguous, stream_chunk});
            if (eof_.load()) {
                // At EOF, push whatever remains — don't wait for a full chunk.
                to_push = std::min({readable, contiguous});
            }

            if (!SDL_PutAudioStreamData(stream_, src, static_cast<int>(to_push))) {
                LOG_ERROR(atom::log::backend::Audio::sdl3,
                          "SDL_PutAudioStreamData failed: " + std::string(SDL_GetError()));
                break;
            }
            read_idx_.store(ri + to_push);
            frames_submitted_.fetch_add(to_push / bytes_per_frame);
        }

        // Phase 2.5: low-frequency debug progress log
        const auto submitted_frames = frames_submitted_.load();
        if (submitted_frames - progress_logged_frames_ >= progress_interval_frames) {
            progress_logged_frames_ = submitted_frames;
            LOG_DEBUG(atom::log::backend::Audio::sdl3,
                      "DecodeLoop (streaming) progress: played_frames=" + std::to_string(submitted_frames) +
                          " queued=" + std::to_string(SDL_GetAudioStreamQueued(stream_)) + " buffered=" +
                          std::to_string(ReadableBytes()) + " eof=" + std::to_string(eof_.load() ? 1 : 0));
        }

        // Phase 3: handle EOF / loop / stop. SDL_GetAudioStreamQueued()
        // reports input bytes, while SDL_GetAudioStreamAvailable() reports
        // converted output bytes. A flushed stream can retain a small input
        // tail that cannot produce another output frame, so completion must
        // be based on output availability rather than queued input bytes.
        //
        // The available() query takes the same stream lock the device callback
        // holds while converting/resampling the current block, and its answer
        // only matters once EOF is reached. For a 44.1 kHz source on a 48 kHz
        // device that lock is the contended one, so it is queried only when
        // EOF makes the result relevant instead of on every throttle pass.
        if (eof_.load() && ReadableBytes() == 0 && SDL_GetAudioStreamAvailable(stream_) == 0) {
            if (loop_.load()) {
                LOG_DEBUG(atom::log::backend::Audio::sdl3, "Looping: rewinding decoder");
                if (decoder_->Rewind()) {
                    eof_ = false;
                    read_idx_ = 0;
                    write_idx_ = 0;
                    frames_submitted_ = 0;
                    progress_logged_frames_ = 0;
                    continue;
                }
                LOG_ERROR(atom::log::backend::Audio::sdl3, "Decoder rewind failed during loop");
            }
            // Drain SDL stream before stopping. Woken immediately when the
            // thread is being stopped, so a Stop() during drain does not wait
            // out a full sleep interval.
            while (thread_running_.load() && SDL_GetAudioStreamAvailable(stream_) > 0) {
                std::unique_lock<std::mutex> lock{wake_mutex_};
                wake_cv_.wait_for(lock, std::chrono::milliseconds(10), [this] { return !thread_running_.load(); });
            }
            if (!thread_running_.load() || state_.load() != atom::audio::AudioSourceState::Playing) {
                break;
            }
            state_.store(atom::audio::AudioSourceState::Stopped);
            LOG_INFO(atom::log::audio::Music, "Playback completed (end of data)");
            break;
        }

        // Phase 4: handle decode error
        if (decode_error_.load() && ReadableBytes() == 0) {
            LOG_ERROR(atom::log::audio::Music, "Playback stopped due to decode error");
            state_.store(atom::audio::AudioSourceState::Stopped);
            break;
        }

        // Throttle the producer loop; wake immediately when Stop()/Pause()/seek
        // asks the thread to leave so a join() from any thread is prompt.
        {
            std::unique_lock<std::mutex> lock{wake_mutex_};
            wake_cv_.wait_for(lock, std::chrono::milliseconds(10), [this] { return !thread_running_.load(); });
        }
    }

    thread_running_ = false;
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "DecodeLoop (streaming) exited");
}

} // namespace atom::backend::sdl3
