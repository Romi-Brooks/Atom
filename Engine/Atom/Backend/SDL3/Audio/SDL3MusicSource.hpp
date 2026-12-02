#ifndef ATOM_SDL3_MUSIC_SOURCE_HPP
#define ATOM_SDL3_MUSIC_SOURCE_HPP

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Audio/AudioSourceRegistry.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioMix.hpp>

#include <Atom/Build/BackendsExport.hpp>

namespace atom::backend::sdl3 {

class SDL3AudioBackend;

// Fully buffered music source: the decoded PCM lives in this object and a
// decode thread feeds the source's SDL_AudioStream *converter*. The converter
// only changes format/rate; the device belongs to the backend, which pulls this
// source from its single mix callback.
class ATOM_BACKENDS_API SDL3MusicSource final : public atom::audio::BackendOwnedSource, public SDL3MixSource {
    public:
        SDL3MusicSource(std::vector<uint8_t> pcmData, const SDL_AudioSpec& spec, SDL3AudioBackend& backend);
        ~SDL3MusicSource() override;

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
        SDL3AudioBackend* backend_ = nullptr;
        // Converter stream: source spec -> backend mix spec. Not a device
        // stream; the backend owns the only device.
        SDL_AudioStream* stream_ = nullptr;

        std::vector<uint8_t> pcm_data_;
        SDL_AudioSpec spec_{};

        std::atomic<atom::audio::AudioSourceState> state_{atom::audio::AudioSourceState::Stopped};
        std::atomic<float> volume_{100.0f};
        std::atomic<bool> loop_{false};
        std::atomic<bool> finished_{false};
        std::atomic<uint64_t> play_cursor_{0};

        std::thread decode_thread_;
        std::atomic<bool> thread_running_{false};

        [[nodiscard]] auto EnsureStream() -> bool;
        auto DecodeLoop() -> void;
};

} // namespace atom::backend::sdl3

#endif // ATOM_SDL3_MUSIC_SOURCE_HPP
