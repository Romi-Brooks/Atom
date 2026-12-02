#include "SDL3AudioBackend.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <system_error>
#include <utility>

#include <SDL3/SDL.h>

#include <Atom/Backend/SDL3/Audio/SDL3MusicSource.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3SFXSource.hpp>
#include <Atom/Backend/SDL3/Audio/SDL3StreamingMusicSource.hpp>
#include <Atom/Core/Concurrency/ThreadRegistry.hpp>
#include <Atom/Core/Log/LogSystem.hpp>

namespace atom::backend::sdl3 {

namespace {
auto ToSDLSpec(const atom::audio::AudioSpec& spec) -> SDL_AudioSpec {
    SDL_AudioFormat format = SDL_AUDIO_S16;
    switch (spec.format) {
    case atom::audio::AudioSampleFormat::Unsigned8:
        format = SDL_AUDIO_U8;
        break;
    case atom::audio::AudioSampleFormat::Signed16:
        format = SDL_AUDIO_S16;
        break;
    case atom::audio::AudioSampleFormat::Signed32:
        format = SDL_AUDIO_S32;
        break;
    case atom::audio::AudioSampleFormat::Float32:
        format = SDL_AUDIO_F32;
        break;
    }
    SDL_AudioSpec result{};
    result.format = format;
    result.channels = static_cast<int>(spec.channels);
    result.freq = static_cast<int>(spec.sample_rate);
    return result;
}

// Room for one mix callback block. A device block is typically 256-1024 frames
// (~2-8 KiB at 48 kHz), so 8 K frames leaves a wide margin without allocating on
// the audio thread in steady state; MixInto only grows beyond it if a backend
// asks for a larger block.
constexpr int mix_block_frames = 8 * 1024;

// How long the output stream may stay awake with nothing playing before it is
// paused. Long enough that a game with sparse SFX does not flip the device on
// every shot, short enough that an idle menu stops feeding silence promptly.
constexpr std::int64_t idle_pause_after_ns = 5'000'000'000;

// The service thread wakes on every hotplug event, and also on this cadence so
// it can retry while no default device exists and run the idle check.
constexpr auto device_service_period = std::chrono::milliseconds{250};
} // namespace

SDL3AudioBackend::SDL3AudioBackend() {
    ResolveMixSpec();
    if (!audio_runtime_.IsValid()) {
        LOG_ERROR(atom::log::backend::Audio::sdl3, "Failed to initialize native SDL3 audio backend");
        return;
    }
    last_playback_ns_.store(SteadyNowNs(), std::memory_order_relaxed);
    LOG_INFO(atom::log::backend::Audio::sdl3,
             "Native SDL3 audio backend initialized (one output stream, mix format f32 " +
                 std::to_string(mix_spec_.freq) + " Hz " + std::to_string(mix_channels) + " ch, " +
                 std::to_string(mix_bytes_per_frame) + " bytes/frame)");

    // Allocated once, off the audio thread, so a steady-state callback never
    // allocates and a device rebuild only ever replaces the stream.
    const auto samples = static_cast<std::size_t>(mix_block_frames) * mix_channels;
    mix_buffer_.assign(samples, 0.0f);
    mix_scratch_.assign(samples, 0.0f);

    // The filter only records "something changed"; all device work happens on
    // the service thread, never inside SDL_PumpEvents.
    event_watch_registered_ = SDL_AddEventWatch(&SDL3AudioBackend::DeviceEventWatch, this);
    if (!event_watch_registered_)
        LOG_WARNING(atom::log::backend::Audio::sdl3,
                    "Cannot observe audio device hotplug: " + std::string{SDL_GetError()});

    try {
        device_service_ = std::thread(&SDL3AudioBackend::DeviceServiceLoop, this);
    } catch (const std::system_error& error) {
        LOG_WARNING(atom::log::backend::Audio::sdl3,
                    std::string{"Audio device service thread could not start: "} + error.what() +
                        "; hotplug recovery is disabled");
    }
}

SDL3AudioBackend::~SDL3AudioBackend() {
    {
        const std::scoped_lock lock{service_mutex_};
        service_stop_ = true;
    }
    service_cv_.notify_all();
    if (device_service_.joinable())
        device_service_.join();

    if (event_watch_registered_) {
        SDL_RemoveEventWatch(&SDL3AudioBackend::DeviceEventWatch, this);
        event_watch_registered_ = false;
    }

    // A source that was never detached keeps a raw pointer here; clearing under
    // the lock is enough because the backend is going away and Quiesce() has
    // already asked every source to release its handles.
    {
        const std::scoped_lock lock{mix_mutex_};
        mix_sources_.clear();
    }
    DestroyDevice();
}

auto SDL3AudioBackend::SteadyNowNs() -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

auto SDL3AudioBackend::ResolveMixSpec() -> void {
    // Ask the device what rate it actually runs at so the mix bus does not
    // resample twice: sources convert to the device rate, and the device stream
    // only converts when the OS later changes that rate (SDL re-migrates it).
    SDL_AudioSpec native{};
    int sample_frames = 0;
    const bool have_device = SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &native, &sample_frames);
    mix_spec_ = SDL_AudioSpec{};
    mix_spec_.format = mix_format;
    mix_spec_.channels = mix_channels;
    mix_spec_.freq = have_device && native.freq > 0 ? native.freq : 48000;
}

auto SDL3AudioBackend::OpenDeviceLocked() -> bool {
    if (device_stream_)
        return true;
    if (!audio_runtime_.IsValid())
        return false;

    device_stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &mix_spec_,
                                               &SDL3AudioBackend::MixCallback, this);
    if (!device_stream_) {
        LOG_ERROR(atom::log::backend::Audio::sdl3,
                  "Failed to open the single SDL3 output stream: " + std::string{SDL_GetError()});
        return false;
    }
    device_paused_ = true;
    device_lost_ = false;
    last_playback_ns_.store(SteadyNowNs(), std::memory_order_relaxed);
    LOG_INFO(atom::log::backend::Audio::sdl3,
             "Single output stream opened: f32 " + std::to_string(mix_spec_.freq) + " Hz " +
                 std::to_string(mix_spec_.channels) + " ch");
    return true;
}

auto SDL3AudioBackend::CloseDeviceLocked() -> void {
    if (!device_stream_)
        return;
    // Destroys the stream and closes the logical device behind it: this is the
    // one teardown that used to happen once per SFX voice.
    SDL_DestroyAudioStream(device_stream_);
    device_stream_ = nullptr;
    device_paused_ = true;
}

auto SDL3AudioBackend::ResumeDeviceLocked() -> bool {
    if (!device_stream_)
        return false;
    if (!SDL_ResumeAudioStreamDevice(device_stream_)) {
        LOG_ERROR(atom::log::backend::Audio::sdl3,
                  "SDL_ResumeAudioStreamDevice failed: " + std::string{SDL_GetError()});
        return false;
    }
    device_paused_ = false;
    return true;
}

auto SDL3AudioBackend::DestroyDevice() -> void {
    const std::scoped_lock lock{device_mutex_};
    shutting_down_ = true;
    if (!device_stream_)
        return;
    CloseDeviceLocked();
    LOG_INFO(atom::log::backend::Audio::sdl3,
             "Single output stream closed (" + std::to_string(mixed_frames_.load()) + " frames mixed, " +
                 std::to_string(audible_frames_.load()) + " audible)");
}

auto SDL3AudioBackend::AttachSource(SDL3MixSource& source) -> bool {
    {
        // Device work happens first and the lock is released before the source
        // is published: the audio callback only takes mix_mutex_, so it can
        // never be blocked behind device_mutex_ while DestroyDevice() waits for
        // it to join.
        const std::scoped_lock device_lock{device_mutex_};
        if (shutting_down_ || !audio_runtime_.IsValid())
            return false;
        if (!device_stream_ && !OpenDeviceLocked())
            return false;
        if (device_paused_ && !ResumeDeviceLocked())
            return false;
        last_playback_ns_.store(SteadyNowNs(), std::memory_order_relaxed);
    }

    const std::scoped_lock mix_lock{mix_mutex_};
    if (std::ranges::find(mix_sources_, &source) == mix_sources_.end())
        mix_sources_.push_back(&source);
    return true;
}

auto SDL3AudioBackend::DetachSource(SDL3MixSource& source) -> void {
    // Taking mix_mutex_ is the whole point: it waits for an in-flight Mix()
    // that is already rendering this source, so the caller can then destroy the
    // converter stream safely.
    const std::scoped_lock lock{mix_mutex_};
    std::erase(mix_sources_, &source);
}

auto SDL3AudioBackend::WakeForPlayback() -> void {
    const std::scoped_lock lock{device_mutex_};
    last_playback_ns_.store(SteadyNowNs(), std::memory_order_relaxed);
    if (shutting_down_ || !device_stream_ || !device_paused_)
        return;
    if (ResumeDeviceLocked())
        LOG_DEBUG(atom::log::backend::Audio::sdl3, "Output stream resumed for playback");
}

auto SDL3AudioBackend::MixInto(SDL_AudioStream& stream, const int bytes) -> void {
    const int frames = bytes / mix_bytes_per_frame;
    if (frames <= 0)
        return;
    const auto samples = static_cast<std::size_t>(frames) * mix_channels;
    const auto usable_bytes = frames * mix_bytes_per_frame;

    if (mix_buffer_.size() < samples) {
        mix_buffer_.resize(samples);
        mix_scratch_.resize(samples);
    }
    std::fill_n(mix_buffer_.begin(), samples, 0.0f);

    int playing = 0;
    {
        const std::scoped_lock lock{mix_mutex_};
        for (auto* source : mix_sources_) {
            if (!source)
                continue;
            if (source->IsPlaying())
                ++playing;
            source->Mix(mix_buffer_.data(), mix_scratch_.data(), frames);
        }
    }
    // Published for the idle logic on the service thread; no lock is needed for
    // a plain counter and a timestamp.
    playing_sources_.store(playing, std::memory_order_relaxed);
    if (playing > 0)
        last_playback_ns_.store(SteadyNowNs(), std::memory_order_relaxed);

    // Float output still clips audibly if the sum leaves [-1, 1]; clamping here
    // keeps the mix bus honest and the driver free of denormal/NaN surprises.
    bool audible = false;
    for (std::size_t i = 0; i < samples; ++i) {
        const float sample = std::clamp(mix_buffer_[i], -1.0f, 1.0f);
        if (sample > 1.0e-4f || sample < -1.0e-4f)
            audible = true;
        mix_buffer_[i] = sample;
    }
    mixed_frames_.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);
    if (audible)
        audible_frames_.fetch_add(static_cast<std::uint64_t>(frames), std::memory_order_relaxed);

    // No logging from the audio thread: a failed push just drops this block.
    SDL_PutAudioStreamData(&stream, mix_buffer_.data(), usable_bytes);
}

auto SDLCALL SDL3AudioBackend::MixCallback(void* userdata, SDL_AudioStream* stream, const int additional_amount,
                                          int /*total_amount*/) -> void {
    if (userdata == nullptr || stream == nullptr || additional_amount <= 0)
        return;
    static_cast<SDL3AudioBackend*>(userdata)->MixInto(*stream, additional_amount);
}

auto SDLCALL SDL3AudioBackend::DeviceEventWatch(void* userdata, SDL_Event* event) -> bool {
    if (userdata == nullptr || event == nullptr)
        return true;
    switch (event->type) {
    case SDL_EVENT_AUDIO_DEVICE_ADDED:
    case SDL_EVENT_AUDIO_DEVICE_REMOVED:
    case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED:
        break;
    default:
        return true;
    }
    if (event->adevice.recording)
        return true; // microphones do not touch the playback stream

    auto& self = *static_cast<SDL3AudioBackend*>(userdata);
    self.pending_device_event_.store(static_cast<int>(event->type), std::memory_order_relaxed);
    self.device_event_pending_.store(true, std::memory_order_release);
    // This runs inside SDL_PumpEvents on the main thread, so it must stay cheap:
    // only record the event and wake the service thread.
    self.service_cv_.notify_one();
    return true;
}

auto SDL3AudioBackend::DeviceServiceLoop() -> void {
    atom::concurrency::ThreadRegistry::ScopedRegistration registration{"AudioDevice"};
    std::unique_lock lock{service_mutex_};
    while (!service_stop_) {
        service_cv_.wait_for(lock, device_service_period, [this] {
            return service_stop_ || device_event_pending_.load(std::memory_order_acquire);
        });
        if (service_stop_)
            break;
        lock.unlock();
        ServiceDevice();
        lock.lock();
    }
}

auto SDL3AudioBackend::ServiceDevice() -> void {
    const bool had_event = device_event_pending_.exchange(false, std::memory_order_acq_rel);
    const int event_type = pending_device_event_.load(std::memory_order_relaxed);

    // A quiet game hits this fast path: no SDL query, only the idle check.
    if (!had_event && !device_lost_.load(std::memory_order_relaxed)) {
        const std::scoped_lock lock{device_mutex_};
        if (!device_stream_ || device_paused_ || shutting_down_)
            return;
        if (playing_sources_.load(std::memory_order_relaxed) > 0)
            return;
        const auto idle_ns = SteadyNowNs() - last_playback_ns_.load(std::memory_order_relaxed);
        if (idle_ns < idle_pause_after_ns)
            return;
        if (SDL_PauseAudioStreamDevice(device_stream_)) {
            device_paused_ = true;
            LOG_INFO(atom::log::backend::Audio::sdl3,
                     "Output stream paused after " + std::to_string(idle_ns / 1'000'000'000) +
                         " s without playback (the device is reopened by the next Play)");
        }
        return;
    }

    SDL_AudioSpec device_spec{};
    int device_frames = 0;
    const bool have_default =
        audio_runtime_.IsValid() &&
        SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &device_spec, &device_frames);

    const std::scoped_lock lock{device_mutex_};
    if (shutting_down_)
        return;

    if (!have_default) {
        if (device_stream_) {
            CloseDeviceLocked();
            LOG_WARNING(atom::log::backend::Audio::sdl3,
                        "No default playback device; output stream closed and will be reopened when one appears");
        }
        if (!device_lost_.exchange(true))
            LOG_WARNING(atom::log::backend::Audio::sdl3,
                        "Audio output suspended: waiting for a default playback device");
        return;
    }

    if (!device_stream_) {
        // Lazy open: the stream exists only while something wants to play. The
        // startup burst of SDL_EVENT_AUDIO_DEVICE_ADDED must not open a device
        // for a silent game. A lost device is reopened on the next Play, or
        // right here when a source is already waiting to be heard again.
        const bool playing = playing_sources_.load(std::memory_order_relaxed) > 0;
        if (!playing) {
            if (device_lost_.exchange(false))
                LOG_INFO(atom::log::backend::Audio::sdl3,
                         "Default playback device is back; audio will open on the next Play");
            return;
        }
        if (OpenDeviceLocked()) {
            device_lost_ = false;
            if (ResumeDeviceLocked())
                LOG_INFO(atom::log::backend::Audio::sdl3,
                         "Default playback device is back; output stream reopened (f32 " +
                             std::to_string(mix_spec_.freq) + " Hz)");
        }
        return;
    }

    if (device_lost_.load()) {
        device_lost_ = false;
        LOG_INFO(atom::log::backend::Audio::sdl3, "Default playback device is back");
        return;
    }

    if (had_event && event_type == SDL_EVENT_AUDIO_DEVICE_REMOVED) {
        // SDL usually migrates a default-opened stream by itself, but rebuilding
        // on the current default is the only way to guarantee we do not keep a
        // zombie device alive after a migration that failed.
        const bool was_playing = playing_sources_.load(std::memory_order_relaxed) > 0;
        CloseDeviceLocked();
        if (OpenDeviceLocked()) {
            if (was_playing)
                ResumeDeviceLocked();
            LOG_INFO(atom::log::backend::Audio::sdl3,
                     "Playback device removed; output stream rebuilt on the current default");
        } else {
            device_lost_ = true;
            LOG_WARNING(atom::log::backend::Audio::sdl3,
                        "Playback device removed and the default device could not be opened; retrying");
        }
        return;
    }

    if (had_event && event_type == SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED) {
        // SDL reports the device format during startup too, so only a rate that
        // actually differs from our mix bus is worth a line: that is the point
        // where the output stream starts converting.
        if (device_spec.freq > 0 && device_spec.freq != mix_spec_.freq) {
            LOG_INFO(atom::log::backend::Audio::sdl3,
                     "Playback device format changed to " + std::to_string(device_spec.freq) + " Hz " +
                         std::to_string(device_spec.channels) + " ch; the output stream keeps converting from " +
                         std::to_string(mix_spec_.freq) + " Hz");
        }
    }
    // ADDED while we are already playing needs no action: SDL migrates the
    // default-opened stream itself.
}

auto SDL3AudioBackend::CreateMusicSource(std::vector<uint8_t> pcm, const atom::audio::AudioSpec& spec)
    -> std::unique_ptr<atom::audio::IAudioSource> {
    if (!audio_runtime_.IsValid())
        return nullptr;
    LOG_INFO(atom::log::backend::Audio::sdl3, "Creating buffered music source");
    auto source = std::make_unique<SDL3MusicSource>(std::move(pcm), ToSDLSpec(spec), *this);
    source->BindRegistry(sources_);
    return source;
}

auto SDL3AudioBackend::CreateStreamingMusicSource(std::unique_ptr<atom::audio::IAudioDecoder> decoder,
                                                  const atom::audio::AudioSpec& spec)
    -> std::unique_ptr<atom::audio::IAudioSource> {
    if (!audio_runtime_.IsValid())
        return nullptr;
    if (!decoder || !decoder->IsOpen())
        return nullptr;
    LOG_INFO(atom::log::backend::Audio::sdl3, "Creating streaming music source from initialized decoder");
    auto source = std::make_unique<SDL3StreamingMusicSource>(std::move(decoder), ToSDLSpec(spec), *this);
    source->BindRegistry(sources_);
    return source;
}

auto SDL3AudioBackend::CreateSFXSource(const std::vector<uint8_t>& pcm, const atom::audio::AudioSpec& spec)
    -> std::unique_ptr<atom::audio::IAudioSource> {
    if (!audio_runtime_.IsValid())
        return nullptr;
    LOG_INFO(atom::log::backend::Audio::sdl3, "Creating SFX source");
    auto source = std::make_unique<SDL3SFXSource>(*this);
    source->SetBuffer(pcm.data(), static_cast<uint32_t>(pcm.size()));
    source->SetSpec(ToSDLSpec(spec));
    source->BindRegistry(sources_);
    return source;
}

auto SDL3AudioBackend::Quiesce() -> void {
    const auto tracked = sources_.TrackedCount();
    if (tracked > 0) {
        LOG_INFO(atom::log::backend::Audio::sdl3,
                 "Detaching " + std::to_string(tracked) + " live source(s) before backend teardown");
    }
    sources_.DetachAll();
}

auto SDL3AudioBackend::IsReady() const -> bool {
    return audio_runtime_.IsValid();
}

} // namespace atom::backend::sdl3
