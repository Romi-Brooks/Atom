#include "SDL3MusicSource.hpp"

#include <algorithm>
#include <chrono>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Numeric/NumericContract.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioBackend.hpp>
#include <Atom/Core/Log/LogSystem.hpp>

namespace atom::backend::sdl3 {

// Target ~100 ms of audio per push — large enough to amortise resampler
// boundary artifacts but small enough to keep latency reasonable.
constexpr double stream_duration = 0.1; // seconds

SDL3MusicSource::SDL3MusicSource(std::vector<uint8_t> pcmData, const SDL_AudioSpec& spec, SDL3AudioBackend& backend)
    : backend_(&backend), pcm_data_(std::move(pcmData)), spec_(spec) {}

auto SDL3MusicSource::EnsureStream() -> bool {
    if (stream_)
        return true;
    if (backend_ == nullptr || pcm_data_.empty()) {
        LOG_WARNING(atom::log::audio::Music, "EnsureStream: no PCM data loaded");
        return false;
    }

    LOG_DEBUG(atom::log::backend::Audio::sdl3,
              "Opening converter: fmt=" + std::to_string(spec_.format) + " freq=" + std::to_string(spec_.freq) +
                  " ch=" + std::to_string(spec_.channels) + " data_bytes=" + std::to_string(pcm_data_.size()));

    // A converter, not a device stream: source format -> the backend's mix
    // format. The single device stream is opened by the backend on first Play.
    stream_ = SDL_CreateAudioStream(&spec_, &backend_->MixSpec());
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
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "Audio converter opened successfully");
    return true;
}

SDL3MusicSource::~SDL3MusicSource() {
    // Detach() releases the converter *and* drops this source from the backend's
    // source registry, so a source destroyed outside a backend switch cannot
    // leave a stale entry behind.
    Detach();
}

auto SDL3MusicSource::ReleaseBackendHandles() -> void {
    // Order matters: join the producer, stop the mixer from touching this
    // source, and only then free the converter the mixer was reading from.
    Stop();
    if (backend_ != nullptr) {
        backend_->DetachSource(*this);
        backend_ = nullptr;
    }
    // Dropping the buffer makes every later Play() a no-op.
    pcm_data_.clear();
    if (stream_) {
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
    finished_ = false;
}

auto SDL3MusicSource::Mix(float* dst, float* temp, int frames) -> void {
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

auto SDL3MusicSource::IsPlaying() const -> bool {
    return state_.load() == atom::audio::AudioSourceState::Playing;
}

auto SDL3MusicSource::Play() -> void {
    if (pcm_data_.empty()) {
        LOG_WARNING(atom::log::audio::Music, "Play() called with no data");
        return;
    }
    if (!EnsureStream())
        return;

    if (state_.load() == atom::audio::AudioSourceState::Paused) {
        state_ = atom::audio::AudioSourceState::Playing;
        if (backend_ != nullptr)
            backend_->WakeForPlayback();
        thread_running_ = true;
        decode_thread_ = std::thread(&SDL3MusicSource::DecodeLoop, this);
        LOG_INFO(atom::log::audio::Music, "Playback resumed");
        return;
    }

    atom::audio::AudioSourceState expected = atom::audio::AudioSourceState::Stopped;
    if (!state_.compare_exchange_strong(expected, atom::audio::AudioSourceState::Playing)) {
        LOG_DEBUG(atom::log::audio::Music,
                  "Play() ignored: state is " + std::to_string(static_cast<int>(state_.load())));
        return;
    }

    play_cursor_ = 0;
    finished_ = false;
    if (backend_ != nullptr)
        backend_->WakeForPlayback();
    thread_running_ = true;
    decode_thread_ = std::thread(&SDL3MusicSource::DecodeLoop, this);
    LOG_INFO(atom::log::audio::Music, "Playback started");
}

auto SDL3MusicSource::Stop() -> void {
    if (state_.load() == atom::audio::AudioSourceState::Stopped && !thread_running_.load() &&
        !decode_thread_.joinable()) {
        LOG_DEBUG(atom::log::audio::Music, "Stop() ignored: playback is already stopped");
        return;
    }
    LOG_DEBUG(atom::log::audio::Music, "Stop requested");
    state_.store(atom::audio::AudioSourceState::Stopped);
    thread_running_ = false;

    // Drop the queued block before joining so the producer cannot stay blocked
    // in a push on a full converter queue.
    if (stream_) {
        SDL_ClearAudioStream(stream_);
    }

    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }

    play_cursor_ = 0;
    finished_ = false;
    LOG_INFO(atom::log::audio::Music, "Playback stopped");
}

auto SDL3MusicSource::Pause() -> void {
    atom::audio::AudioSourceState expected = atom::audio::AudioSourceState::Playing;
    if (!state_.compare_exchange_strong(expected, atom::audio::AudioSourceState::Paused)) {
        LOG_DEBUG(atom::log::audio::Music, "Pause() ignored: playback is not active");
        return;
    }
    thread_running_ = false;
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    LOG_DEBUG(atom::log::audio::Music, "Playback paused");
}

auto SDL3MusicSource::GetState() const -> atom::audio::AudioSourceState {
    return state_.load();
}

auto SDL3MusicSource::SetVolume(float volume) -> void {
    // Numeric contract (ARCH-006): clamped and NaN-free before the gain is set.
    const float clamped = atom::numeric::SanitizeVolume(volume);
    volume_.store(clamped);
    if (stream_) {
        SDL_SetAudioStreamGain(stream_, clamped / 100.0f);
    }
}

auto SDL3MusicSource::GetVolume() const -> float {
    return volume_.load();
}

auto SDL3MusicSource::SetLooping(bool loop) -> void {
    loop_.store(loop);
}

auto SDL3MusicSource::IsLooping() const -> bool {
    return loop_.load();
}

auto SDL3MusicSource::SetPlayingOffset(const float seconds) -> bool {
    const auto bytes_per_frame = static_cast<std::size_t>(SDL_AUDIO_BYTESIZE(spec_.format)) * spec_.channels;
    if (spec_.freq == 0 || bytes_per_frame == 0 || pcm_data_.empty())
        return false;
    // Numeric contract (ARCH-006): a NaN/infinite position would make the frame
    // conversion UB.
    float requested = 0.0f;
    if (!atom::numeric::TrySanitizeOffsetSeconds(seconds, requested))
        return false;
    const auto total_frames = pcm_data_.size() / bytes_per_frame;
    const auto target_frame = static_cast<std::size_t>(requested * static_cast<float>(spec_.freq));
    play_cursor_ = (std::min)(target_frame, total_frames) * bytes_per_frame;
    finished_ = false;
    // Drop audio the decode thread already queued, otherwise the old position
    // keeps playing for up to a chunk before the seek is audible.
    if (stream_) {
        SDL_ClearAudioStream(stream_);
        SDL_SetAudioStreamGain(stream_, volume_.load() / 100.0f);
    }
    return true;
}

auto SDL3MusicSource::GetPlayingOffset() const -> float {
    if (spec_.freq == 0)
        return 0.0f;
    const auto bytesPerFrame = SDL_AUDIO_BYTESIZE(spec_.format) * spec_.channels;
    if (bytesPerFrame == 0)
        return 0.0f;
    return static_cast<float>(play_cursor_.load()) / (static_cast<float>(spec_.freq) * bytesPerFrame);
}

auto SDL3MusicSource::IsSeekable() const -> bool {
    return !pcm_data_.empty() && spec_.format != 0 && spec_.freq != 0;
}

auto SDL3MusicSource::IsFinished() const -> bool {
    return finished_.load() && state_.load() == atom::audio::AudioSourceState::Stopped;
}

auto SDL3MusicSource::DecodeLoop() -> void {
    // Compute a reasonable push size (~100 ms of audio) so resampler
    // boundary artifacts are minimised.  Clamp to [4096, 1 MiB].
    const auto bytes_per_frame = SDL_AUDIO_BYTESIZE(spec_.format) * spec_.channels;
    const auto chunk_frames = static_cast<std::size_t>(spec_.freq * stream_duration);
    const std::size_t stream_chunk =
        std::clamp(chunk_frames * bytes_per_frame, std::size_t{4096}, std::size_t{1048576});

    LOG_DEBUG(atom::log::backend::Audio::sdl3, "DecodeLoop started: chunk=" + std::to_string(stream_chunk) +
                                                   " total=" + std::to_string(pcm_data_.size()) +
                                                   " loop=" + std::to_string(loop_.load()));

    auto last_debug_log = std::chrono::steady_clock::now();

    while (thread_running_.load() && state_.load() == atom::audio::AudioSourceState::Playing) {

        auto cursor = play_cursor_.load();
        if (cursor < pcm_data_.size()) {
            // Never run far ahead of the converter: while the output device is
            // paused (idle timeout, device loss) nobody drains it, and pushing a
            // long clip would pin the whole queue in memory.
            if (SDL_GetAudioStreamQueued(stream_) > static_cast<int>(stream_chunk * 4)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            const auto remaining = pcm_data_.size() - cursor;
            const auto toPush = (std::min)(stream_chunk, remaining);

            if (!SDL_PutAudioStreamData(stream_, pcm_data_.data() + cursor, static_cast<int>(toPush))) {
                LOG_ERROR(atom::log::backend::Audio::sdl3,
                          "SDL_PutAudioStreamData failed: " + std::string(SDL_GetError()));
                break;
            }
            play_cursor_.store(cursor + toPush);

            // Throttled debug: log push progress every 3 seconds
            const auto now = std::chrono::steady_clock::now();
            if (now - last_debug_log >= std::chrono::seconds(3)) {
                LOG_DEBUG(atom::log::backend::Audio::sdl3, "Pushed " + std::to_string(toPush) +
                                                               " bytes, cursor=" + std::to_string(cursor + toPush) +
                                                               "/" + std::to_string(pcm_data_.size()));
                last_debug_log = now;
            }
        } else {
            if (loop_.load()) {
                play_cursor_ = 0;
                LOG_DEBUG(atom::log::backend::Audio::sdl3, "Looping: rewound cursor to 0");
                continue;
            }
            // SDL queues input bytes separately from converted output. Flush
            // the converter so the final resampler tail is not stranded.
            if (stream_ && !SDL_FlushAudioStream(stream_)) {
                LOG_ERROR(atom::log::audio::Music, "SDL_FlushAudioStream failed: " + std::string(SDL_GetError()));
            }
            // Wait for the mix bus to consume the converted tail before stopping.
            while (thread_running_.load() && state_.load() == atom::audio::AudioSourceState::Playing &&
                   SDL_GetAudioStreamAvailable(stream_) > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!thread_running_.load() || state_.load() != atom::audio::AudioSourceState::Playing) {
                break;
            }
            state_.store(atom::audio::AudioSourceState::Stopped);
            finished_ = true;
            LOG_INFO(atom::log::audio::Music, "Playback completed (end of data)");
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    thread_running_ = false;
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "DecodeLoop exited");
}

} // namespace atom::backend::sdl3
