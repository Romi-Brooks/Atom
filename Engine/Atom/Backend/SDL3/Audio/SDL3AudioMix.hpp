#ifndef ATOM_SDL3_AUDIO_MIX_HPP
#define ATOM_SDL3_AUDIO_MIX_HPP

#include <SDL3/SDL.h>

namespace atom::backend::sdl3 {

// The one format every source is converted to before it reaches the mix bus.
//
// The backend opens exactly one output stream in this format and sums every
// active source into it: one device, many decoders. A source therefore never
// opens (or owns) an audio device of its own, which is both the cheap shape for
// driver/hotplug churn and the shape SDL's default-device migration is written
// for -- there is only one stream to migrate.
inline constexpr SDL_AudioFormat mix_format = SDL_AUDIO_F32;
inline constexpr int mix_channels = 2;
inline constexpr int mix_bytes_per_frame = mix_channels * static_cast<int>(sizeof(float));

// One PCM producer the backend mixes into its output stream.
//
// Mix() runs on SDL's audio thread while the backend holds its mixer lock, so
// it must be realtime-safe: no allocation, no logging, no blocking I/O.
// `dst` is interleaved stereo float that already contains the other sources'
// output for this block; `temp` is scratch with room for `frames * mix_channels`
// floats. Add into `dst`, never overwrite it, and never write past `frames`.
class SDL3MixSource {
    public:
        virtual ~SDL3MixSource() = default;
        virtual auto Mix(float* dst, float* temp, int frames) -> void = 0;
        // True while the source is in the Playing state. The backend uses this
        // only to decide when the output device may be paused; Mix() itself is
        // called for every attached source regardless of state.
        [[nodiscard]] virtual auto IsPlaying() const -> bool = 0;
};

} // namespace atom::backend::sdl3

#endif // ATOM_SDL3_AUDIO_MIX_HPP
