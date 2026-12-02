#ifndef ATOM_BACKEND_SDL3_AUDIO_BACKEND_HPP
#define ATOM_BACKEND_SDL3_AUDIO_BACKEND_HPP

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include <Atom/Backend/Contracts/Audio/AudioSourceRegistry.hpp>
#include <Atom/Backend/Contracts/Audio/IAudioBackend.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3AudioMix.hpp>
#include <Atom/Backend/SDL3/Core/SDLRuntime.hpp>

#include <Atom/Build/BackendsExport.hpp>

namespace atom::backend::sdl3 {

// Native SDL3 playback backend: **one** output device stream, **many** decoders.
//
// Every source (buffered music, streaming music, SFX voices) owns only an
// SDL_AudioStream *converter* -- source format in, mix format out -- and the
// backend pulls all of them in its single device get-callback. Nothing but the
// backend ever opens a device or a logical device, so:
//  - playing/stopping one SFX does not open/close a device driver;
//  - a default-device change (Bluetooth -> speakers, 44.1 kHz -> 48 kHz) has a
//    single stream to migrate, and SDL stays in charge of the conversion;
//  - shutting the backend down destroys one stream instead of every logical
//    device the session ever created.
//
// A small service thread owns device hotplug and idle handling: it listens to
// SDL's audio-device events (through an SDL_AddEventWatch filter that only
// records "something changed"), rebuilds the output stream when the device it
// played on disappeared, retries while no default device exists, and pauses the
// stream after a few seconds without any playing source.
class ATOM_BACKENDS_API SDL3AudioBackend final : public atom::audio::IAudioBackend {
    public:
        SDL3AudioBackend();
        ~SDL3AudioBackend() override;

        [[nodiscard]] auto CreateMusicSource(std::vector<uint8_t> pcm, const atom::audio::AudioSpec& spec)
            -> std::unique_ptr<atom::audio::IAudioSource> override;
        // Create a streaming music source backed by an opened atom::audio::IAudioDecoder.
        // The decoder is consumed (moved) — it will be closed by the source on destruction.
        [[nodiscard]] auto CreateStreamingMusicSource(std::unique_ptr<atom::audio::IAudioDecoder> decoder,
                                                      const atom::audio::AudioSpec& spec)
            -> std::unique_ptr<atom::audio::IAudioSource> override;
        [[nodiscard]] auto CreateSFXSource(const std::vector<uint8_t>& pcm, const atom::audio::AudioSpec& spec)
            -> std::unique_ptr<atom::audio::IAudioSource> override;
        [[nodiscard]] auto IsReady() const -> bool;

        // Stops and releases every source this backend created. Called by
        // BackendRuntime before the backend is destroyed: destroying the backend
        // releases the SDL audio subsystem lease, and SDL_QuitSubSystem destroys
        // every remaining SDL_AudioStream in the process, so no source may still
        // hold one at that point.
        auto Quiesce() -> void override;

        // --- mixer plumbing (backend-internal, not part of IAudioBackend) -----
        // Format every source converts to before it is mixed. Stable for the
        // backend's whole lifetime, so a source can build its converter before
        // it starts.
        [[nodiscard]] auto MixSpec() const -> const SDL_AudioSpec& {
            return mix_spec_;
        }
        // Registers `source` with the single output stream, opening the device
        // on first use. Returns false when the device cannot be opened; the
        // source then stays unusable (Play() is a no-op), never half-attached.
        auto AttachSource(SDL3MixSource& source) -> bool;
        // Forgets `source` and blocks until no mix callback is touching it. A
        // source must call this *before* it destroys the stream Mix() reads
        // from, otherwise the audio thread could pull from freed memory.
        auto DetachSource(SDL3MixSource& source) -> void;
        // Called by a source when it (re)starts playback, so an idle-paused
        // device is woken before its first block is needed.
        auto WakeForPlayback() -> void;

    private:
        auto ResolveMixSpec() -> void;
        auto SteadyNowNs() -> std::int64_t;
        // All three helpers require device_mutex_ to be held by the caller.
        auto OpenDeviceLocked() -> bool;
        auto CloseDeviceLocked() -> void;
        auto ResumeDeviceLocked() -> bool;
        auto DestroyDevice() -> void;

        auto MixInto(SDL_AudioStream& stream, int bytes) -> void;
        static auto SDLCALL MixCallback(void* userdata, SDL_AudioStream* stream, int additional_amount,
                                       int total_amount) -> void;

        // Hotplug + idle handling lives on its own thread so the event filter
        // never does device work inside SDL_PumpEvents.
        static auto SDLCALL DeviceEventWatch(void* userdata, SDL_Event* event) -> bool;
        auto DeviceServiceLoop() -> void;
        auto ServiceDevice() -> void;

        SDLSubsystemLease audio_runtime_{SDLSubsystem::Audio};
        atom::audio::AudioSourceRegistry sources_;

        // The device exists from the first Play until the backend is destroyed:
        // it is never opened/closed per source, and it is never opened at all
        // for a session that plays no audio.
        std::mutex device_mutex_;
        SDL_AudioStream* device_stream_ = nullptr;
        SDL_AudioSpec mix_spec_{};
        bool device_paused_ = true;
        // Set under device_mutex_ when the stream is being destroyed, so a late
        // Play() cannot reopen a device behind the destructor's back.
        bool shutting_down_ = false;
        // True while no default playback device exists; the service thread keeps
        // retrying until one appears.
        std::atomic<bool> device_lost_{false};
        bool event_watch_registered_ = false;

        // The mix list is only touched under mix_mutex_, including by the audio
        // callback, so a source is never destroyed while it renders. The device
        // and mix locks are never held at the same time: Attach opens/resumes
        // the stream first, then publishes the source, and the callback only
        // ever takes mix_mutex_. That keeps destruction (which joins the audio
        // thread) free of lock-order cycles.
        std::mutex mix_mutex_;
        std::vector<SDL3MixSource*> mix_sources_;
        std::vector<float> mix_buffer_;
        std::vector<float> mix_scratch_;

        // Mixed/audible frame counters, reported once when the stream closes.
        // They answer "did the device callback actually run, and did any source
        // put signal on the bus?" without logging from the audio thread.
        std::atomic<std::uint64_t> mixed_frames_{0};
        std::atomic<std::uint64_t> audible_frames_{0};

        // Idle pause: the callback publishes how many sources are playing and
        // when sound was last produced; the service thread pauses the device
        // once that is stale, and WakeForPlayback() resumes it.
        std::atomic<int> playing_sources_{0};
        std::atomic<std::int64_t> last_playback_ns_{0};

        std::thread device_service_;
        std::mutex service_mutex_;
        std::condition_variable service_cv_;
        bool service_stop_ = false;
        std::atomic<bool> device_event_pending_{false};
        std::atomic<int> pending_device_event_{0};
};

} // namespace atom::backend::sdl3

#endif // ATOM_BACKEND_SDL3_AUDIO_BACKEND_HPP
