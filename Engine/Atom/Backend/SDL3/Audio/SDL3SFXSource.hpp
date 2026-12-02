#ifndef ATOM_SDL3_SFX_SOURCE_HPP
#define ATOM_SDL3_SFX_SOURCE_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Audio/AudioSourceRegistry.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioMix.hpp>

#include <Atom/Build/BackendsExport.hpp>

namespace atom::backend::sdl3 {

class SDL3AudioBackend;

// Buffered one-shot/looping sound effect voice on native SDL3.
//
// The voice owns a converter stream (clip format -> mix format), not a device
// stream: it is fed from the backend's single mix callback, which keeps looping
// exact (the mix callback is the only writer of the read cursor) and makes
// completion observable: drained_ is only set once every byte has been handed
// to the converter.
class ATOM_BACKENDS_API SDL3SFXSource final : public atom::audio::BackendOwnedSource, public SDL3MixSource {
    public:
        explicit SDL3SFXSource(SDL3AudioBackend& backend);
        ~SDL3SFXSource() override;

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
        auto SetBuffer(const uint8_t* data, uint32_t length) -> void override;

        // Set the audio format spec (must be called before Play, alongside SetBuffer)
        auto SetSpec(const SDL_AudioSpec& spec) -> void;

        // SDL3MixSource: feeds this voice from the mix thread and adds its
        // converted block into the bus. No logging, no allocation.
        auto Mix(float* dst, float* temp, int frames) -> void override;
        [[nodiscard]] auto IsPlaying() const -> bool override;

    protected:
        auto ReleaseBackendHandles() -> void override;

    private:
        auto EnsureStream() -> bool;
        // Pushes up to `bytes` bytes of the clip into the converter. Called from
        // Mix(), i.e. on the audio thread.
        auto Feed(SDL_AudioStream& stream, int bytes) -> void;

        SDL3AudioBackend* backend_ = nullptr;
        SDL_AudioStream* stream_ = nullptr;
        std::vector<uint8_t> pcm_data_;
        SDL_AudioSpec spec_{};
        std::atomic<float> volume_{100.0f};
        std::atomic<bool> looping_{false};
        std::atomic<atom::audio::AudioSourceState> state_{atom::audio::AudioSourceState::Stopped};
        // Byte offset of the next sample handed to the converter. Written by the
        // audio thread, read by GetPlayingOffset()/SetPlayingOffset().
        std::atomic<std::size_t> feed_cursor_{0};
        // Set by the audio thread once every byte has been handed over and the
        // source is not looping.
        std::atomic<bool> drained_{false};
        // Set by SetPlayingOffset() so the next Play() keeps the seek target
        // instead of rewinding to the beginning.
        std::atomic<bool> seek_pending_{false};
};

} // namespace atom::backend::sdl3

#endif // ATOM_SDL3_SFX_SOURCE_HPP
