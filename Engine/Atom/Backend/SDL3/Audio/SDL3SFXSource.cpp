#include "SDL3SFXSource.hpp"

#include <algorithm>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Numeric/NumericContract.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioBackend.hpp>
#include <Atom/Core/Log/LogSystem.hpp>

namespace atom::backend::sdl3 {

SDL3SFXSource::SDL3SFXSource(SDL3AudioBackend& backend) : backend_(&backend) {}

SDL3SFXSource::~SDL3SFXSource() {
    // Detach() rather than ReleaseBackendHandles(): a source destroyed outside a
    // backend switch must also leave the backend's source registry.
    Detach();
}

auto SDL3SFXSource::SetSpec(const SDL_AudioSpec& spec) -> void {
    spec_ = spec;
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "SetSpec: fmt=" + std::to_string(spec_.format) +
                                                   " freq=" + std::to_string(spec_.freq) +
                                                   " ch=" + std::to_string(spec_.channels));
}

auto SDL3SFXSource::EnsureStream() -> bool {
    if (stream_)
        return true;
    if (spec_.format == 0) {
        LOG_ERROR(atom::log::backend::Audio::sdl3, "EnsureStream aborted: format=0 (spec not set)");
        return false;
    }
    if (backend_ == nullptr) {
        LOG_WARNING(atom::log::backend::Audio::sdl3, "EnsureStream aborted: the backend was already shut down");
        return false;
    }

    LOG_DEBUG(atom::log::backend::Audio::sdl3, "Opening converter: fmt=" + std::to_string(spec_.format) +
                                                   " freq=" + std::to_string(spec_.freq) +
                                                   " ch=" + std::to_string(spec_.channels));

    // One converter per voice, one device for the process: the voice is
    // therefore cheap to create and destroy, and playing it never touches the
    // audio driver or the default-device migration path.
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

    LOG_DEBUG(atom::log::backend::Audio::sdl3, "Audio converter opened");
    return true;
}

auto SDL3SFXSource::SetBuffer(const uint8_t* data, uint32_t length) -> void {
    pcm_data_.assign(data, data + length);
    feed_cursor_ = 0;
    drained_ = false;
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "SetBuffer: " + std::to_string(length) + " bytes");
}

auto SDL3SFXSource::Mix(float* dst, float* temp, int frames) -> void {
    if (stream_ == nullptr || frames <= 0)
        return;
    if (state_.load() != atom::audio::AudioSourceState::Playing)
        return;

    const int want = frames * mix_bytes_per_frame;
    // Top the converter up before pulling: a voice that holds only a few
    // hundred milliseconds cannot rely on a producer thread.
    if (!drained_.load() && SDL_GetAudioStreamAvailable(stream_) < want)
        Feed(*stream_, (std::max)(want, 4096));

    const int got = SDL_GetAudioStreamData(stream_, temp, want);
    if (got <= 0)
        return;
    const int samples = got / static_cast<int>(sizeof(float));
    for (int i = 0; i < samples; ++i)
        dst[i] += temp[i];
}

auto SDL3SFXSource::Feed(SDL_AudioStream& stream, const int bytes) -> void {
    if (state_.load() != atom::audio::AudioSourceState::Playing)
        return;
    if (bytes <= 0 || pcm_data_.empty())
        return;

    const auto cursor = feed_cursor_.load();
    if (cursor >= pcm_data_.size()) {
        if (!looping_.load()) {
            drained_ = true;
            return;
        }
        feed_cursor_ = 0;
    }

    const auto effective_cursor = feed_cursor_.load();
    const auto remaining = pcm_data_.size() - effective_cursor;
    const auto to_push = (std::min)(remaining, static_cast<std::size_t>(bytes));
    if (to_push == 0)
        return;

    if (!SDL_PutAudioStreamData(&stream, pcm_data_.data() + effective_cursor, static_cast<int>(to_push))) {
        // No logging from the audio thread; report completion so the voice is
        // reclaimed instead of spinning on a broken stream.
        drained_ = true;
        return;
    }
    feed_cursor_.store(effective_cursor + to_push);
}

auto SDL3SFXSource::IsPlaying() const -> bool {
    return state_.load() == atom::audio::AudioSourceState::Playing;
}

auto SDL3SFXSource::Play() -> void {
    if (pcm_data_.empty()) {
        LOG_WARNING(atom::log::audio::Music, "Play() called with empty data");
        return;
    }
    if (!EnsureStream()) {
        LOG_WARNING(atom::log::audio::Music, "Play() aborted: cannot open stream");
        return;
    }

    // Resume a paused voice from where it stopped; every other entry restarts
    // from the beginning unless SetPlayingOffset() asked for a position.
    if (state_.load() != atom::audio::AudioSourceState::Paused) {
        if (!seek_pending_.exchange(false)) {
            feed_cursor_ = 0;
        }
        SDL_ClearAudioStream(stream_);
    }
    seek_pending_ = false;
    drained_ = false;
    SDL_SetAudioStreamGain(stream_, volume_.load() / 100.0f);
    state_ = atom::audio::AudioSourceState::Playing;
    if (backend_ != nullptr)
        backend_->WakeForPlayback();
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "Playback started: " + std::to_string(pcm_data_.size()) +
                                                   " bytes, loop=" + std::to_string(looping_.load() ? 1 : 0));
}

auto SDL3SFXSource::Stop() -> void {
    state_ = atom::audio::AudioSourceState::Stopped;
    feed_cursor_ = 0;
    drained_ = false;
    if (!stream_)
        return;
    SDL_ClearAudioStream(stream_);
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "Playback stopped");
}

auto SDL3SFXSource::Pause() -> void {
    if (!stream_)
        return;
    state_ = atom::audio::AudioSourceState::Paused;
    LOG_DEBUG(atom::log::backend::Audio::sdl3, "Playback paused");
}

auto SDL3SFXSource::GetState() const -> atom::audio::AudioSourceState {
    return state_.load();
}

auto SDL3SFXSource::SetVolume(const float volume) -> void {
    // Numeric contract (ARCH-006): clamped and NaN-free before the gain is set.
    volume_ = atom::numeric::SanitizeVolume(volume);
    if (stream_) {
        SDL_SetAudioStreamGain(stream_, volume_.load() / 100.0f);
    }
}

auto SDL3SFXSource::GetVolume() const -> float {
    return volume_.load();
}

auto SDL3SFXSource::SetLooping(bool loop) -> void {
    looping_ = loop;
    if (!loop)
        drained_ = false;
}

auto SDL3SFXSource::IsLooping() const -> bool {
    return looping_.load();
}

auto SDL3SFXSource::SetPlayingOffset(const float seconds) -> bool {
    const auto bytes_per_frame = static_cast<std::size_t>(SDL_AUDIO_BYTESIZE(spec_.format)) * spec_.channels;
    if (bytes_per_frame == 0 || spec_.freq == 0 || pcm_data_.empty())
        return false;
    // Numeric contract (ARCH-006): a NaN/infinite position would make the frame
    // conversion UB.
    float requested = 0.0f;
    if (!atom::numeric::TrySanitizeOffsetSeconds(seconds, requested))
        return false;
    const auto target = static_cast<std::size_t>(requested * static_cast<float>(spec_.freq)) * bytes_per_frame;
    feed_cursor_ = (std::min)(target, pcm_data_.size());
    drained_ = false;
    seek_pending_ = true;
    if (stream_)
        SDL_ClearAudioStream(stream_);
    return true;
}

auto SDL3SFXSource::GetPlayingOffset() const -> float {
    const auto bytesPerFrame = static_cast<std::size_t>(SDL_AUDIO_BYTESIZE(spec_.format)) * spec_.channels;
    if (bytesPerFrame == 0 || spec_.freq == 0)
        return 0.0f;
    return static_cast<float>(feed_cursor_.load()) /
           (static_cast<float>(spec_.freq) * static_cast<float>(bytesPerFrame));
}

auto SDL3SFXSource::IsSeekable() const -> bool {
    // Not a design requirement for short voices, but the feed cursor makes it
    // exact, so the capability is advertised rather than hidden.
    return !pcm_data_.empty() && spec_.format != 0 && spec_.freq != 0;
}

auto SDL3SFXSource::IsFinished() const -> bool {
    // "Finished" means: every byte was handed to the converter, no loop is
    // requested, and the converter has drained (the mix bus consumed it).
    if (looping_.load() || !drained_.load())
        return false;
    if (!stream_)
        return true;
    return SDL_GetAudioStreamAvailable(stream_) == 0;
}

auto SDL3SFXSource::ReleaseBackendHandles() -> void {
    state_ = atom::audio::AudioSourceState::Stopped;
    feed_cursor_ = 0;
    drained_ = false;
    seek_pending_ = false;
    // Leave the mix bus before freeing the converter the mix callback reads.
    if (backend_ != nullptr) {
        backend_->DetachSource(*this);
        backend_ = nullptr;
    }
    // Dropping the buffer makes every later Play() a no-op, so a detached voice
    // can never reopen a stream on a backend that no longer owns it.
    pcm_data_.clear();
    if (stream_) {
        // SDL owns the converter's buffers; destroying it from the caller's
        // thread (not from the audio callback) is what SDL_DestroyAudioStream
        // expects, and DetachSource() above already fenced off the callback.
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
    }
}

} // namespace atom::backend::sdl3
