/**
  * @file           : SDLGPU2D.cpp
  * @author         : Romi Brooks
  * @brief          : Implements SDL_GPU encoding for the 2D render contract.
  * @attention      : SDL_GPU native objects remain private to this backend.
  * @date           : 2026/9/4
  Copyright (c) 2026 Romi Brooks, All rights reserved.
**/

// SDL_GPU implementation of atom::render::IRender2DContext. This is the
// backend half of Renderer2D: it owns the built-in batched 2D pipeline
// (Primitive2D), the per-frame vertex/index staging path and the opaque
// texture/sampler handle maps. No SDL types escape this file's interface.

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <Atom/Backend/SDL3/Core/SDLRuntime.hpp>
#include <Atom/Backend/SDLGPU/Device/SDLGPUDevice.hpp>
#include <Atom/Backend/SDLGPU/Pipelines/SDLGPU2DPipelineFactory.hpp>
#include <Atom/Core/Log/LogSystem.hpp>

namespace atom::backend::sdlgpu {
namespace {

constexpr std::size_t vertex_stride = sizeof(render::Vertex2D);
static_assert(vertex_stride == 32, "Vertex2D layout must stay a clean 32 bytes");

constexpr uint32_t max_2d_vertices = 65535;
constexpr uint32_t max_2d_indices = 196605;

using PhaseClock = std::chrono::steady_clock;

inline auto PhaseNow() -> PhaseClock::time_point {
    return PhaseClock::now();
}

inline auto MsSince(const PhaseClock::time_point& start) -> double {
    return std::chrono::duration<double, std::milli>(PhaseClock::now() - start).count();
}

// Adds its lifetime to `target`, so every early return is still accounted for.
struct PhaseTimer {
        explicit PhaseTimer(double& target) : target_{target}, start_{PhaseNow()} {}
        ~PhaseTimer() { target_ += MsSince(start_); }
        PhaseTimer(const PhaseTimer&) = delete;
        auto operator=(const PhaseTimer&) -> PhaseTimer& = delete;

    private:
        double& target_;
        PhaseClock::time_point start_;
};

} // namespace

auto SDLGPUDevice::Initialize2D(const std::filesystem::path& shader_root) -> bool {
    if (pipeline_2d_)
        return true;
    if (pipeline_2d_init_failed_)
        return false;
    if (!device_)
        return false;
    shader_root_2d_ = shader_root;

    if (!CreateSDLGPU2DPipelineSet(device_, static_cast<SDL_GPUTextureFormat>(info_.swapchain_format), shader_root,
                                   pipeline_set_)) {
        pipeline_2d_init_failed_ = true;
        return false;
    }
    pipeline_2d_ = pipeline_set_.primitive;
    return true;
}

auto SDLGPUDevice::SetPostProcess2D(const render::PostProcess2DParams& params) -> void {
    postprocess_params_ = params;
    if (!std::isfinite(postprocess_params_.amount))
        postprocess_params_.amount = 0.0f;
    if (!std::isfinite(postprocess_params_.scanline))
        postprocess_params_.scanline = 0.0f;
    if (!std::isfinite(postprocess_params_.noise))
        postprocess_params_.noise = 0.0f;
    if (!std::isfinite(postprocess_params_.time))
        postprocess_params_.time = 0.0f;
    if (!std::isfinite(postprocess_params_.direction))
        postprocess_params_.direction = 0.0f;
    if (!std::isfinite(postprocess_params_.corner_radius))
        postprocess_params_.corner_radius = 0.0f;
    if (!std::isfinite(postprocess_params_.feather))
        postprocess_params_.feather = 0.0f;
    postprocess_params_.corner_radius = std::max(0.0f, postprocess_params_.corner_radius);
    postprocess_params_.feather = std::max(0.0f, postprocess_params_.feather);
    postprocess_params_.amount = std::max(0.0f, postprocess_params_.amount);
    postprocess_params_.scanline = std::max(0.0f, postprocess_params_.scanline);
    postprocess_params_.noise = std::max(0.0f, postprocess_params_.noise);
    postprocess_params_.progress = std::clamp(postprocess_params_.progress, 0.0f, 1.0f);
    postprocess_params_.intensity = std::max(0.0f, postprocess_params_.intensity);
}

auto SDLGPUDevice::ResolvePostProcess2D() -> bool {
    auto& frame = CurrentFrame();
    if (postprocess_params_.effect == render::PostProcess2DEffect::None || !frame.postprocess_encoded)
        return true;
    PhaseTimer postprocess_timer{Phases().postprocess_ms};
    if (!EncodePostProcess(frame.postprocess_texture, frame.postprocess_width, frame.postprocess_height)) {
        LOG_ERROR(atom::log::backend::sdl3::Render, "Renderer2D post-process pass failed");
        return false;
    }
    frame.encoded = true;
    return true;
}

auto SDLGPUDevice::CreatePostProcessTexture(const uint32_t width, const uint32_t height) -> SDL_GPUTexture* {
    // Counted because a size that flips every frame turns this into a per-frame
    // vkCreateImage/vkAllocateMemory, which is milliseconds on Vulkan and looks
    // like "the encoder is slow" from the outside.
    ++Phases().postprocess_targets;
    SDL_GPUTextureCreateInfo targetInfo{SDL_GPU_TEXTURETYPE_2D,
                                        static_cast<SDL_GPUTextureFormat>(info_.swapchain_format),
                                        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                        width,
                                        height,
                                        1,
                                        1,
                                        SDL_GPU_SAMPLECOUNT_1,
                                        0};
    auto* texture = SDL_CreateGPUTexture(device_, &targetInfo);
    if (!texture) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "Failed to create Renderer2D post-process target: " + std::string{SDL_GetError()});
    }
    return texture;
}

auto SDLGPUDevice::EnsurePostProcessTarget(const uint32_t width, const uint32_t height) -> bool {
    auto& frame = CurrentFrame();
    if (frame.postprocess_texture && frame.postprocess_width == width && frame.postprocess_height == height)
        return true;
    if (frame.postprocess_texture)
        SDL_ReleaseGPUTexture(device_, frame.postprocess_texture);
    if (frame.blur_texture) {
        SDL_ReleaseGPUTexture(device_, frame.blur_texture);
        frame.blur_texture = nullptr;
    }
    frame.postprocess_texture = CreatePostProcessTexture(width, height);
    if (!frame.postprocess_texture) {
        frame.postprocess_width = frame.postprocess_height = 0;
        return false;
    }
    frame.postprocess_width = width;
    frame.postprocess_height = height;
    return true;
}

auto SDLGPUDevice::EncodePostProcess(SDL_GPUTexture* source, const uint32_t width, const uint32_t height) -> bool {
    auto& frame = CurrentFrame();
    if (postprocess_params_.effect == render::PostProcess2DEffect::None)
        return true;
    auto* pipeline =
        GetOrCreateSDLGPUPostProcessPipeline(device_, static_cast<SDL_GPUTextureFormat>(info_.swapchain_format),
                                             shader_root_2d_, postprocess_params_.effect, pipeline_set_);
    if (!pipeline || !source || !frame.swapchain_texture || samplers_2d_.empty())
        return false;
    SDL_GPUColorTargetInfo target{};
    target.texture = frame.swapchain_texture;
    target.load_op = frame.encoded ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
    target.clear_color = {clear_color_.r / 255.0f, clear_color_.g / 255.0f, clear_color_.b / 255.0f,
                          clear_color_.a / 255.0f};
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_Rect scissor{0, 0, static_cast<int>(width), static_cast<int>(height)};
    if (postprocess_params_.has_region) {
        const auto& region = postprocess_params_.region;
        const auto left = std::clamp(static_cast<int>(std::floor(region.x - postprocess_params_.feather)), 0,
                                     static_cast<int>(width));
        const auto top = std::clamp(static_cast<int>(std::floor(region.y - postprocess_params_.feather)), 0,
                                    static_cast<int>(height));
        const auto right =
            std::clamp(static_cast<int>(std::ceil(region.x + region.width + postprocess_params_.feather)), left,
                       static_cast<int>(width));
        const auto bottom =
            std::clamp(static_cast<int>(std::ceil(region.y + region.height + postprocess_params_.feather)), top,
                       static_cast<int>(height));
        scissor = {left, top, right - left, bottom - top};
    }
    if (scissor.w <= 0 || scissor.h <= 0)
        return true;
    const auto draw = [&](const SDL_GPUColorTargetInfo& color_target, SDL_GPUTexture* input, SDL_GPUSampler* sampler,
                          const SDL_Rect& clip, const auto& uniforms) {
        auto* pass = SDL_BeginGPURenderPass(frame.command_buffer, &color_target, 1, nullptr);
        if (!pass)
            return false;
        const SDL_GPUViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        SDL_SetGPUViewport(pass, &viewport);
        SDL_SetGPUScissor(pass, &clip);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        const SDL_GPUTextureSamplerBinding binding{input, sampler};
        SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
        SDL_PushGPUFragmentUniformData(frame.command_buffer, 0, &uniforms, sizeof(uniforms));
        SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
        SDL_EndGPURenderPass(pass);
        return true;
    };
    if (postprocess_params_.effect == render::PostProcess2DEffect::GaussianBlur) {
        if (!gaussian_sampler_) {
            SDL_GPUSamplerCreateInfo info{};
            info.min_filter = SDL_GPU_FILTER_LINEAR;
            info.mag_filter = SDL_GPU_FILTER_LINEAR;
            info.address_mode_u = info.address_mode_v = info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
            gaussian_sampler_ = SDL_CreateGPUSampler(device_, &info);
        }
        if (!frame.blur_texture)
            frame.blur_texture = CreatePostProcessTexture(width, height);
        if (!gaussian_sampler_ || !frame.blur_texture)
            return false;

        struct alignas(16) BlurParams {
                float radius;
                float corner_radius;
                float feather;
                float mask_enabled;
                float region_x;
                float region_y;
                float region_w;
                float region_h;
                float vertical;
                float unused[3];
        } blur{};
        blur.radius = postprocess_params_.amount;
        // Include the maximum vertical kernel footprint around the final scissor.
        constexpr int padding = 65;
        const int first_row = std::max(0, scissor.y - padding);
        const int end_row = std::min(static_cast<int>(height), scissor.y + scissor.h + padding);
        const SDL_Rect horizontal_clip{scissor.x, first_row, scissor.w, end_row - first_row};
        SDL_GPUColorTargetInfo horizontal{};
        horizontal.texture = frame.blur_texture;
        horizontal.load_op = SDL_GPU_LOADOP_CLEAR;
        horizontal.store_op = SDL_GPU_STOREOP_STORE;
        if (!draw(horizontal, source, gaussian_sampler_, horizontal_clip, blur))
            return false;

        const auto& region = postprocess_params_.region;
        blur.corner_radius = postprocess_params_.corner_radius;
        blur.feather = postprocess_params_.feather;
        blur.mask_enabled = postprocess_params_.has_region ? 1.0f : 0.0f;
        blur.region_x = region.x / static_cast<float>(width);
        blur.region_y = region.y / static_cast<float>(height);
        blur.region_w = region.width / static_cast<float>(width);
        blur.region_h = region.height / static_cast<float>(height);
        blur.vertical = 1.0f;
        return draw(target, frame.blur_texture, gaussian_sampler_, scissor, blur);
    }
    struct alignas(16) Params {
            float a;
            float b;
            float c;
            float d;
            float region_x;
            float region_y;
            float region_w;
            float region_h;
            float corner_radius;
            float feather;
            float unused0;
            float unused1;
    } params{};
    if (postprocess_params_.effect == render::PostProcess2DEffect::ChromaticAberration) {
        params = {postprocess_params_.amount, postprocess_params_.scanline, postprocess_params_.noise,
                  postprocess_params_.time};
    } else if (postprocess_params_.effect == render::PostProcess2DEffect::Glitch) {
        params = {postprocess_params_.progress, postprocess_params_.intensity, postprocess_params_.time,
                  postprocess_params_.direction};
    }
    const auto& region = postprocess_params_.region;
    if (postprocess_params_.has_region) {
        params.region_x = static_cast<float>(region.x) / static_cast<float>(width);
        params.region_y = static_cast<float>(region.y) / static_cast<float>(height);
        params.region_w = static_cast<float>(region.width) / static_cast<float>(width);
        params.region_h = static_cast<float>(region.height) / static_cast<float>(height);
    } else {
        params.region_x = 0.0f;
        params.region_y = 0.0f;
        params.region_w = 1.0f;
        params.region_h = 1.0f;
    }
    params.corner_radius = postprocess_params_.corner_radius;
    params.feather = postprocess_params_.feather;
    params.unused0 = postprocess_params_.has_region ? 1.0f : 0.0f; // uMask.z: mask enabled
    return draw(target, source, samplers_2d_.begin()->second, scissor, params);
}

auto SDLGPUDevice::CreateTexture2D(const uint32_t width, const uint32_t height) -> render::Texture2D {
    if (!device_ || width == 0 || height == 0) {
        LOG_WARNING(atom::log::backend::sdl3::Render, "CreateTexture2D rejected invalid device or zero-sized texture");
        return render::invalid_texture_2d;
    }
    ++Phases().texture_creates;
    SDL_GPUTextureCreateInfo info{SDL_GPU_TEXTURETYPE_2D,
                                  SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                  width,
                                  height,
                                  1,
                                  1,
                                  SDL_GPU_SAMPLECOUNT_1,
                                  0};
    auto* texture = SDL_CreateGPUTexture(device_, &info);
    if (!texture) {
        LOG_ERROR(atom::log::backend::sdl3::Render, "SDL_CreateGPUTexture failed for " + std::to_string(width) +
                                                               "x" + std::to_string(height) + ": " + SDL_GetError());
        return render::invalid_texture_2d;
    }
    const render::Texture2D handle = next_texture_2d_++;
    textures_2d_.emplace(handle, SDLGPU2DTextureEntry{texture, width, height});
    LOG_DEBUG(atom::log::backend::sdl3::Render, "Created Renderer2D texture handle " + std::to_string(handle) +
                                                           " (" + std::to_string(width) + "x" + std::to_string(height) +
                                                           ")");
    return handle;
}

auto SDLGPUDevice::UpdateTexture2D(const render::Texture2D texture, const void* pixels, const uint32_t pitch_bytes)
    -> bool {
    const auto it = textures_2d_.find(texture);
    if (it == textures_2d_.end()) {
        LOG_WARNING(atom::log::backend::sdl3::Render, "UpdateTexture2D rejected an invalid handle");
        return false;
    }
    return UpdateTexture2DRegion(texture, 0, 0, it->second.width, it->second.height, pixels, pitch_bytes);
}

auto SDLGPUDevice::UpdateTexture2DRegion(const render::Texture2D texture, const uint32_t x, const uint32_t y,
                                         const uint32_t width, const uint32_t height, const void* pixels,
                                         const uint32_t source_pitch_bytes) -> bool {
    auto& frame = CurrentFrame();
    const auto it = textures_2d_.find(texture);
    if (it == textures_2d_.end() || !pixels) {
        LOG_WARNING(atom::log::backend::sdl3::Render,
                    "UpdateTexture2D rejected an invalid handle or null pixel buffer");
        return false;
    }
    if (!frame.command_buffer) {
        LOG_WARNING(atom::log::backend::sdl3::Render, "UpdateTexture2D requires an active GPU frame");
        return false;
    }
    auto* sdlTexture = it->second.texture;
    if (!sdlTexture)
        return false;
    const uint32_t textureWidth = it->second.width;
    const uint32_t textureHeight = it->second.height;
    if (width == 0 || height == 0 || x > textureWidth || y > textureHeight || width > textureWidth - x ||
        height > textureHeight - y) {
        LOG_ERROR(atom::log::backend::sdl3::Render, "UpdateTexture2DRegion rejected an out-of-bounds region");
        return false;
    }
    if (width > std::numeric_limits<uint32_t>::max() / 4u) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "UpdateTexture2D rejected a texture whose row size overflows");
        return false;
    }
    const uint32_t rowBytes = width * 4;
    if (height > std::numeric_limits<uint32_t>::max() / rowBytes) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "UpdateTexture2D rejected a texture whose upload size overflows");
        return false;
    }
    if (source_pitch_bytes != 0 && source_pitch_bytes < rowBytes) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "UpdateTexture2D rejected a source pitch smaller than one RGBA8 row");
        return false;
    }
    const auto* src = static_cast<const uint8_t*>(pixels);

    SDL_GPUTransferBufferCreateInfo transferInfo{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, rowBytes * height, 0};
    auto* transfer = SDL_CreateGPUTransferBuffer(device_, &transferInfo);
    if (!transfer) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "SDL_CreateGPUTransferBuffer failed during texture upload: " + std::string{SDL_GetError()});
        return false;
    }
    auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(device_, transfer, false));
    if (!mapped) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "SDL_MapGPUTransferBuffer failed during texture upload: " + std::string{SDL_GetError()});
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        return false;
    }
    const uint32_t sourceStride = source_pitch_bytes == 0 ? rowBytes : source_pitch_bytes;
    for (uint32_t row = 0; row < height; ++row)
        std::memcpy(mapped + row * rowBytes, src + row * sourceStride, rowBytes);
    SDL_UnmapGPUTransferBuffer(device_, transfer);

    auto* copy = SDL_BeginGPUCopyPass(frame.command_buffer);
    if (!copy) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "SDL_BeginGPUCopyPass failed during texture upload: " + std::string{SDL_GetError()});
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        return false;
    }
    SDL_GPUTextureTransferInfo source{transfer, 0, width, height};
    SDL_GPUTextureRegion target{sdlTexture, 0, 0, x, y, 0, width, height, 1};
    SDL_ClearError();
    SDL_UploadToGPUTexture(copy, &source, &target, true);
    {
        const char* sdlErr = SDL_GetError();
        if (sdlErr && *sdlErr) {
            LOG_ERROR(atom::log::backend::sdl3::Render,
                      "SDL_UploadToGPUTexture reported an error: " + std::string{sdlErr});
        }
    }
    SDL_EndGPUCopyPass(copy);
    // The transfer is still referenced by the open command buffer; release it
    // once this frame's fence completes (see FrameContext::pending_transfers).
    frame.pending_transfers.push_back(transfer);
    return true;
}

auto SDLGPUDevice::DestroyTexture2D(const render::Texture2D texture) -> void {
    const auto it = textures_2d_.find(texture);
    if (it == textures_2d_.end())
        return;
    if (it->second.texture) {
        ++Phases().texture_destroys;
        SDL_ReleaseGPUTexture(device_, it->second.texture);
    }
    textures_2d_.erase(it);
}

auto SDLGPUDevice::CreateSampler2D(const render::Sampler2DDesc& desc) -> render::Sampler2D {
    if (!device_)
        return render::invalid_sampler_2d;
    SDL_GPUSamplerCreateInfo info{};
    info.min_filter = desc.min_filter == render::Filter2D::Linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    info.mag_filter = desc.mag_filter == render::Filter2D::Linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    info.address_mode_u = desc.address_u == render::AddressMode2D::Repeat ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT
                                                                          : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    info.address_mode_v = desc.address_v == render::AddressMode2D::Repeat ? SDL_GPU_SAMPLERADDRESSMODE_REPEAT
                                                                          : SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    auto* sampler = SDL_CreateGPUSampler(device_, &info);
    if (!sampler) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "SDL_CreateGPUSampler failed: " + std::string{SDL_GetError()});
        return render::invalid_sampler_2d;
    }
    const render::Sampler2D handle = next_sampler_2d_++;
    samplers_2d_.emplace(handle, sampler);
    return handle;
}

auto SDLGPUDevice::DestroySampler2D(const render::Sampler2D sampler) -> void {
    const auto it = samplers_2d_.find(sampler);
    if (it == samplers_2d_.end())
        return;
    if (it->second)
        SDL_ReleaseGPUSampler(device_, it->second);
    samplers_2d_.erase(it);
}

auto SDLGPUDevice::Submit2DFrame(const render::Render2DFrame& frame) -> bool {
    auto& ctx = CurrentFrame();
    if (!device_ || !ctx.command_buffer || !ctx.swapchain_texture)
        return false;
    if (!pipeline_2d_ && !Initialize2D(shader_root_2d_))
        return false;
    if (frame.vertex_count == 0 || frame.index_count == 0 || !frame.vertices || !frame.indices)
        return true; // nothing to draw; EndFrame() issues the clear pass
    if (!frame.view_projection || (frame.item_count > 0 && !frame.items))
        return false;
    if (frame.vertex_count > max_2d_vertices || frame.index_count > max_2d_indices) {
        LOG_ERROR(atom::log::backend::sdl3::Render, "Renderer2D frame exceeds the backend chunk capacity");
        return false;
    }
    for (uint32_t itemIndex = 0; itemIndex < frame.item_count; ++itemIndex) {
        const auto& item = frame.items[itemIndex];
        if (item.first_index > frame.index_count || item.index_count > frame.index_count - item.first_index) {
            LOG_ERROR(atom::log::backend::sdl3::Render,
                      "Renderer2D rejected an item with an out-of-range index span");
            return false;
        }
        for (uint32_t index = item.first_index; index < item.first_index + item.index_count; ++index) {
            if (frame.indices[index] >= frame.vertex_count ||
                item.vertex_offset > frame.vertex_count - frame.indices[index] - 1) {
                LOG_ERROR(atom::log::backend::sdl3::Render,
                          "Renderer2D rejected an item whose effective vertex index is out of range");
                return false;
            }
        }
    }

    const auto size = GetOutputSize();
    const uint32_t width = static_cast<uint32_t>(size.GetX());
    const uint32_t height = static_cast<uint32_t>(size.GetY());
    if (width == 0 || height == 0)
        return false;
    const bool postProcessActive = GetOrCreateSDLGPUPostProcessPipeline(
        device_, static_cast<SDL_GPUTextureFormat>(info_.swapchain_format), shader_root_2d_,
        postprocess_params_.effect, pipeline_set_) && EnsurePostProcessTarget(width, height);

    const uint32_t vertexBytes = frame.vertex_count * static_cast<uint32_t>(vertex_stride);
    const uint32_t indexBytes = static_cast<uint32_t>(frame.index_count) * sizeof(uint32_t);

    // Reserve headroom per frame slot so small changes in visible geometry
    // do not trigger new GPU allocations on each successive high-water mark.
    const auto ensure_geometry_buffer = [this](SDL_GPUBuffer*& buffer, uint32_t& capacity, uint32_t required,
                                               uint32_t limit, uint32_t stride, SDL_GPUBufferUsageFlags usage,
                                               const char* label) {
        if (buffer && capacity >= required)
            return true;
        uint32_t reserved = std::min(std::bit_ceil(required), limit);
        SDL_GPUBufferCreateInfo info{usage, reserved * stride, 0};
        auto* replacement = SDL_CreateGPUBuffer(device_, &info);
        if (!replacement && reserved != required) {
            reserved = required;
            info.size = reserved * stride;
            replacement = SDL_CreateGPUBuffer(device_, &info);
        }
        if (!replacement)
            return false;
        if (buffer)
            SDL_ReleaseGPUBuffer(device_, buffer);
        buffer = replacement;
        capacity = reserved;
        LOG_DEBUG(atom::log::backend::sdl3::Render,
                  std::string{"Renderer2D "} + label + " capacity resized to " + std::to_string(capacity));
        return true;
    };
    if (!ensure_geometry_buffer(ctx.vertex_buffer, ctx.vertex_capacity, frame.vertex_count, max_2d_vertices,
                                static_cast<uint32_t>(vertex_stride), SDL_GPU_BUFFERUSAGE_VERTEX, "vertex") ||
        !ensure_geometry_buffer(ctx.index_buffer, ctx.index_capacity, frame.index_count, max_2d_indices,
                                sizeof(uint32_t), SDL_GPU_BUFFERUSAGE_INDEX, "index")) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "Renderer2D failed to allocate GPU geometry buffers: " + std::string{SDL_GetError()});
        return false;
    }

    // Reuse a persistent upload staging buffer instead of creating and freeing
    // one every segment of every frame (the high-frequency alloc/free was the
    // main GPU-allocator pressure behind the frame-time regression).
    const auto upload_start = PhaseNow();
    auto* transfer = AcquireUploadBuffer(vertexBytes + indexBytes);
    if (!transfer) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "Renderer2D failed to allocate geometry transfer buffer: " + std::string{SDL_GetError()});
        return false;
    }
    auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(device_, transfer, false));
    if (!mapped) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "Renderer2D failed to map geometry transfer buffer: " + std::string{SDL_GetError()});
        return false;
    }
    std::memcpy(mapped, frame.vertices, vertexBytes);
    std::memcpy(mapped + vertexBytes, frame.indices, indexBytes);
    SDL_UnmapGPUTransferBuffer(device_, transfer);

    auto* copy = SDL_BeginGPUCopyPass(ctx.command_buffer);
    if (!copy) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "Renderer2D failed to begin geometry copy pass: " + std::string{SDL_GetError()});
        return false;
    }
    SDL_GPUTransferBufferLocation vertexSource{transfer, 0};
    SDL_GPUBufferRegion vertexTarget{ctx.vertex_buffer, 0, vertexBytes};
    SDL_UploadToGPUBuffer(copy, &vertexSource, &vertexTarget, true);
    SDL_GPUTransferBufferLocation indexSource{transfer, vertexBytes};
    SDL_GPUBufferRegion indexTarget{ctx.index_buffer, 0, indexBytes};
    SDL_UploadToGPUBuffer(copy, &indexSource, &indexTarget, true);
    SDL_EndGPUCopyPass(copy);
    Phases().encoder_upload_ms += MsSince(upload_start);
    // Persistent: the buffer stays in this frame's upload pool and is reused
    // the next time this context comes around (fence-ordered).

    SDL_GPUColorTargetInfo target{};
    target.texture = postProcessActive ? ctx.postprocess_texture : ctx.swapchain_texture;
    const auto& clear = clear_color_;
    if (postProcessActive) {
        // The card pass must not manufacture a full-screen opaque background;
        // transparent texels are composited over the direct background pass.
        target.clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
    } else {
        target.clear_color = {clear.r / 255.0f, clear.g / 255.0f, clear.b / 255.0f, clear.a / 255.0f};
    }
    target.load_op = postProcessActive ? (ctx.postprocess_encoded ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR)
                                       : (ctx.encoded ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR);
    target.store_op = SDL_GPU_STOREOP_STORE;

    const auto pass_start = PhaseNow();
    auto* pass = SDL_BeginGPURenderPass(ctx.command_buffer, &target, 1, nullptr);
    if (!pass) {
        LOG_ERROR(atom::log::backend::sdl3::Render,
                  "Renderer2D failed to begin render pass: " + std::string{SDL_GetError()});
        return false;
    }
    SDL_GPUViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    SDL_SetGPUViewport(pass, &viewport);
    SDL_BindGPUGraphicsPipeline(pass, pipeline_2d_);
    SDL_PushGPUVertexUniformData(ctx.command_buffer, 0, frame.view_projection, sizeof(float) * 16);

    SDL_GPUBufferBinding vertexBinding{ctx.vertex_buffer, 0};
    SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
    SDL_GPUBufferBinding indexBinding{ctx.index_buffer, 0};
    SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);

    bool allItemsValid = true;
    Phases().encoder_pass_ms += MsSince(pass_start);
    const auto items_start = PhaseNow();
    ++Phases().segments;
    for (uint32_t i = 0; i < frame.item_count; ++i) {
        const auto& item = frame.items[i];
        if (item.index_count == 0)
            continue;
        const auto textureIt = textures_2d_.find(item.texture);
        const auto samplerIt = samplers_2d_.find(item.sampler);
        if (textureIt == textures_2d_.end() || !textureIt->second.texture || samplerIt == samplers_2d_.end() ||
            !samplerIt->second) {
            LOG_ERROR(atom::log::backend::sdl3::Render,
                      "Renderer2D skipped an item with an invalid texture or sampler handle");
            allItemsValid = false;
            continue;
        }
        SDL_GPUTextureSamplerBinding binding{textureIt->second.texture, samplerIt->second};
        SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);

        if (item.clip_w >= 0.0f) {
            if (!std::isfinite(item.clip_x) || !std::isfinite(item.clip_y) || !std::isfinite(item.clip_w) ||
                !std::isfinite(item.clip_h) || item.clip_h < 0.0f) {
                LOG_ERROR(atom::log::backend::sdl3::Render,
                          "Renderer2D skipped an item with an invalid scissor rectangle");
                allItemsValid = false;
                continue;
            }
            const int framebufferWidth = static_cast<int>(width);
            const int framebufferHeight = static_cast<int>(height);
            const int left = std::clamp(static_cast<int>(std::floor(item.clip_x)), 0, framebufferWidth);
            const int top = std::clamp(static_cast<int>(std::floor(item.clip_y)), 0, framebufferHeight);
            const int right =
                std::clamp(static_cast<int>(std::ceil(item.clip_x + item.clip_w)), left, framebufferWidth);
            const int bottom =
                std::clamp(static_cast<int>(std::ceil(item.clip_y + item.clip_h)), top, framebufferHeight);
            SDL_Rect scissor{left, top, right - left, bottom - top};
            // SDL3 rejects zero-area scissor rectangles (and Vulkan requires a
            // non-zero extent); an empty intersection has no visible pixels.
            if (scissor.w <= 0 || scissor.h <= 0)
                continue;
            SDL_SetGPUScissor(pass, &scissor);
        } else {
            // SDL_GPU has no "disable scissor" call: SDL_SetGPUScissor rejects
            // NULL (see SDL_gpu.c CHECK_PARAM(scissor == NULL)), so passing NULL
            // would silently leave the previous item's scissor bound. Restore
            // the full framebuffer rectangle, matching SDL's own gpu renderer
            // (SDL_render_gpu.c SetViewportAndScissor).
            const SDL_Rect fullScissor{0, 0, static_cast<int>(width), static_cast<int>(height)};
            SDL_SetGPUScissor(pass, &fullScissor);
        }
        SDL_DrawGPUIndexedPrimitives(pass, item.index_count, 1, item.first_index, item.vertex_offset, 0);
    }
    Phases().encoder_items_ms += MsSince(items_start);
    Phases().items += frame.item_count;
    SDL_EndGPURenderPass(pass);
    if (postProcessActive)
        ctx.postprocess_encoded = true;
    else
        ctx.encoded = true;
    return allItemsValid;
}

auto SDLGPUDevice::GetMax2DVertices() const -> uint32_t {
    return max_2d_vertices;
}
auto SDLGPUDevice::GetMax2DIndices() const -> uint32_t {
    return max_2d_indices;
}

auto SDLGPUDevice::Release2DResources() -> void {
    if (device_) {
        ReleaseSDLGPU2DPipelineSet(device_, pipeline_set_);
        pipeline_2d_ = nullptr;
        if (gaussian_sampler_) {
            SDL_ReleaseGPUSampler(device_, gaussian_sampler_);
            gaussian_sampler_ = nullptr;
        }
        for (auto& frame : frames_) {
            if (frame.postprocess_texture) {
                SDL_ReleaseGPUTexture(device_, frame.postprocess_texture);
                frame.postprocess_texture = nullptr;
            }
            if (frame.blur_texture) {
                SDL_ReleaseGPUTexture(device_, frame.blur_texture);
                frame.blur_texture = nullptr;
            }
            if (frame.vertex_buffer) {
                SDL_ReleaseGPUBuffer(device_, frame.vertex_buffer);
                frame.vertex_buffer = nullptr;
            }
            if (frame.index_buffer) {
                SDL_ReleaseGPUBuffer(device_, frame.index_buffer);
                frame.index_buffer = nullptr;
            }
            for (auto* transfer : frame.pending_transfers) {
                if (transfer)
                    SDL_ReleaseGPUTransferBuffer(device_, transfer);
            }
            for (auto& slot : frame.upload_pool) {
                if (slot.buffer)
                    SDL_ReleaseGPUTransferBuffer(device_, slot.buffer);
            }
            frame.pending_transfers.clear();
            frame.upload_pool.clear();
            frame.upload_cursor = 0;
            frame.vertex_capacity = 0;
            frame.index_capacity = 0;
            frame.postprocess_width = frame.postprocess_height = 0;
            frame.postprocess_encoded = false;
        }
        for (auto& [handle, entry] : textures_2d_) {
            if (entry.texture)
                SDL_ReleaseGPUTexture(device_, entry.texture);
        }
        for (auto& [handle, sampler] : samplers_2d_) {
            if (sampler)
                SDL_ReleaseGPUSampler(device_, sampler);
        }
    }
    textures_2d_.clear();
    samplers_2d_.clear();
    next_texture_2d_ = 1;
    next_sampler_2d_ = 1;
    postprocess_params_ = {};
    pipeline_2d_init_failed_ = false;
    frame_index_ = 0;
}

} // namespace atom::backend::sdlgpu
