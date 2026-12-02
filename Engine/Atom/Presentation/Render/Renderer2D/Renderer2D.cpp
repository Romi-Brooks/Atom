/**
  * @file           : Renderer2D.cpp
  * @author         : Romi Brooks
  * @brief          : Implements the backend-neutral batched 2D renderer.
  * @attention      : Backend-specific encoding is delegated through render contracts.
  * @date           : 2026/9/4
  Copyright (c) 2026 Romi Brooks, All rights reserved.
**/

#include "Renderer2D.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>

#include <Atom/Backend/Contracts/Numeric/NumericContract.hpp>
#include <Atom/Backend/Contracts/Render/IRenderDevice.hpp>
#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Core/Utilities/Font/SystemFont.hpp>
#include <Atom/Core/Utilities/Utf8/Utf8.hpp>
#include <Atom/Presentation/Render/Text/Font.hpp>
#include <Atom/Presentation/Render/Core/RenderGraph.hpp>
#include <Atom/Resources/Filesystem/Vfs.hpp>

namespace atom::render {
namespace {

constexpr float min_zoom = 0.001f;
constexpr float max_text_size = 512.0f;
constexpr float atlas_size_quantum = 0.5f;
constexpr uint32_t page_size = 1024;
constexpr int glyph_padding = 2; // transparent border between glyphs
constexpr float two_pi = 6.28318530717958647692f;

auto SameClip(const Rect& a, const Rect& b) -> bool {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

auto NextCodepoint(std::string_view text, std::size_t& index) -> uint32_t {
    if (index >= text.size())
        return 0;
    const auto lead = static_cast<uint8_t>(text[index]);
    if (lead < 0x80) {
        ++index;
        return lead;
    }
    std::size_t length = 0;
    uint32_t codepoint = 0;
    uint32_t minimum = 0;
    if ((lead & 0xE0) == 0xC0) {
        length = 2;
        codepoint = lead & 0x1F;
        minimum = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        codepoint = lead & 0x0F;
        minimum = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        codepoint = lead & 0x07;
        minimum = 0x10000;
    } else
        return 0;
    if (index + length > text.size())
        return 0;
    for (std::size_t k = 1; k < length; ++k) {
        const auto byte = static_cast<uint8_t>(text[index + k]);
        if ((byte & 0xC0) != 0x80)
            return 0;
        codepoint = (codepoint << 6) | (byte & 0x3F);
    }
    if (codepoint < minimum || codepoint > 0x10ffffu || (codepoint >= 0xd800u && codepoint <= 0xdfffu))
        return 0;
    index += length;
    return codepoint;
}

auto QuantizeAtlasSize(const float size_px) -> float {
    return std::round(size_px / atlas_size_quantum) * atlas_size_quantum;
}

auto IsAsciiWordCodepoint(const uint32_t codepoint) -> bool {
    return codepoint >= 0x21u && codepoint <= 0x7eu;
}

auto ToRenderRect(const algo::Rect& rect) -> Rect {
    return {rect.x, rect.y, rect.width, rect.height};
}

// A single glyph's laid-out pen origin, in logical pixels. `x` is the position
// after kerning (where the glyph's origin lands); `y` is its line's top.
// (Struct definitions live in Renderer2D.hpp as TextGlyphRun / TextLayoutResult
// so the per-renderer layout cache can store them.)

// The single source of truth for text shaping and word-wrap. DrawText expands
// the returned glyphs into atlas quads; MeasureText reads only width/height.
// Any change to how text lays out belongs here and nowhere else.
auto LayoutText(const Font& font, const std::string_view text, const float size_px, const float max_width,
                const float start_x, const float start_y) -> TextLayoutResult {
    TextLayoutResult result{};
    if (text.empty())
        return result;

    const float atlas_size = QuantizeAtlasSize(size_px);
    const float scale = font.ScaleForPixelHeight(atlas_size);
    const auto metrics = font.MetricsForPixelHeight(atlas_size);
    result.line_height = metrics.ascent - metrics.descent + metrics.line_gap;

    const float limit = max_width > 0.0f ? start_x + max_width : std::numeric_limits<float>::infinity();

    float cursor_x = start_x;
    float cursor_y = start_y;
    uint32_t previous = 0;
    std::size_t line_count = 1;

    const auto measure_run = [&](const std::size_t run_start, const std::size_t run_end, uint32_t run_previous) {
        float advance = 0.0f;
        std::size_t run_index = run_start;
        while (run_index < run_end) {
            const auto before = run_index;
            const uint32_t cp = NextCodepoint(text, run_index);
            if (cp == 0) {
                if (run_index == before)
                    ++run_index;
                continue;
            }
            advance += font.Advance(cp, run_previous, scale);
            run_previous = cp;
        }
        return advance;
    };

    const auto emit = [&](const uint32_t cp) {
        const float base_advance = font.Advance(cp, 0, scale);
        cursor_x += font.Advance(cp, previous, scale) - base_advance;
        previous = cp;
        result.glyphs.push_back(TextGlyphRun{cp, cursor_x, cursor_y});
        cursor_x += base_advance;
        result.width = std::max(result.width, cursor_x - start_x);
    };

    std::size_t index = 0;
    while (index < text.size()) {
        const auto previous_index = index;
        const uint32_t cp = NextCodepoint(text, index);
        if (cp == 0) {
            if (index == previous_index)
                ++index;
            continue;
        }
        if (cp == '\n') {
            cursor_x = start_x;
            cursor_y += result.line_height;
            previous = 0;
            ++line_count;
            continue;
        }
        if (cp == '\r')
            continue;
        if (cp == ' ') {
            cursor_x += font.Advance(cp, previous, scale);
            previous = cp;
            result.width = std::max(result.width, cursor_x - start_x);
            continue;
        }
        if (cp == '\t') {
            const float tab_width = std::max(font.Advance(' ', 0, scale) * 4.0f, 1.0f);
            const float column = std::max(cursor_x - start_x, 0.0f);
            cursor_x = start_x + (std::floor(column / tab_width) + 1.0f) * tab_width;
            previous = 0;
            result.width = std::max(result.width, cursor_x - start_x);
            continue;
        }
        if (IsAsciiWordCodepoint(cp)) {
            const std::size_t word_start = previous_index;
            std::size_t word_end = index;
            while (word_end < text.size()) {
                const std::size_t probe_start = word_end;
                const uint32_t probe = NextCodepoint(text, word_end);
                if (!IsAsciiWordCodepoint(probe)) {
                    word_end = probe_start;
                    break;
                }
            }
            if (cursor_x + measure_run(word_start, word_end, previous) > limit && cursor_x > start_x) {
                cursor_x = start_x;
                cursor_y += result.line_height;
                previous = 0;
                ++line_count;
            }
            index = word_start;
            while (index < word_end) {
                const auto word_index = index;
                const uint32_t word_cp = NextCodepoint(text, index);
                if (word_cp == 0) {
                    if (index == word_index)
                        ++index;
                    continue;
                }
                emit(word_cp);
            }
            continue;
        }
        const float advance = font.Advance(cp, previous, scale);
        if (cursor_x + advance > limit && cursor_x > start_x) {
            cursor_x = start_x;
            cursor_y += result.line_height;
            previous = 0;
            ++line_count;
        }
        emit(cp);
    }

    result.height = static_cast<float>(line_count) * result.line_height;
    return result;
}

// Grows a scissor by the glyph-padding inset. Text glyphs may ink outside
// their pen origin (side bearings), and the backend rounds scissor edges to
// whole framebuffer pixels; without this margin the first/last glyph of a
// clipped run can be shaved off. Graphics ops keep the exact clip.
auto ExpandClipForBearing(const Rect& clip) -> Rect {
    const float inset = static_cast<float>(glyph_padding);
    return Rect{clip.x - inset, clip.y - inset, clip.width + inset * 2.0f, clip.height + inset * 2.0f};
}

auto ClampColor(const Color& color) -> std::array<float, 4> {
    return {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f};
}

} // namespace

auto TextLayoutKeyHash::operator()(const TextLayoutKey& key) const noexcept -> std::size_t {
    std::size_t h = std::hash<const void*>{}(key.font);
    const auto mix = [&h](const std::size_t value) {
        h ^= value + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    };
    mix(std::hash<float>{}(key.size_px));
    mix(std::hash<float>{}(key.max_width));
    mix(std::hash<std::string>{}(key.text));
    return h;
}

Renderer2D::Renderer2D() = default;

Renderer2D::~Renderer2D() {
    Shutdown();
}

auto Renderer2D::Initialize(IRenderDevice& device, const std::filesystem::path& shader_root) -> bool {
    if (initialized_) {
        if (device_ != &device) {
            LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D cannot switch devices without Shutdown");
            return false;
        }
        return true;
    }
    // A fresh pool generation. Handles created before a previous Shutdown()
    // keep the old, already-cleared state, so they can never reclaim a texture
    // that belongs to this generation.
    texture_pool_state_ = std::make_shared<TexturePoolState>();
    context_ = dynamic_cast<IRender2DContext*>(&device);
    if (!context_ || !context_->Initialize2D(shader_root)) {
        LOG_ERROR(atom::log::render::Renderer2D,
                  "Renderer2D: the active device has no usable 2D context (shader root: " + shader_root.string() + ")");
        context_ = nullptr;
        return false;
    }
    device_ = &device;
    sampler_ = context_->CreateSampler2D(
        {Filter2D::Linear, Filter2D::Linear, AddressMode2D::ClampToEdge, AddressMode2D::ClampToEdge});
    if (sampler_ == render::invalid_sampler_2d) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D failed to create its default sampler");
        Shutdown();
        return false;
    }
    nearest_sampler_ = context_->CreateSampler2D(
        {Filter2D::Nearest, Filter2D::Nearest, AddressMode2D::ClampToEdge, AddressMode2D::ClampToEdge});
    if (nearest_sampler_ == render::invalid_sampler_2d) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D failed to create its nearest-neighbour sampler");
        Shutdown();
        return false;
    }
    glyph_sampler_ = context_->CreateSampler2D(
        {Filter2D::Linear, Filter2D::Linear, AddressMode2D::ClampToEdge, AddressMode2D::ClampToEdge});
    if (glyph_sampler_ == render::invalid_sampler_2d) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D failed to create its glyph atlas sampler");
        Shutdown();
        return false;
    }
    white_texture_ = CreateTexture(1, 1, nullptr);
    if (!white_texture_) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D failed to create its white fallback texture");
        Shutdown();
        return false;
    }
    constexpr uint8_t white_pixel[4] = {255, 255, 255, 255};
    UpdateTexture(*white_texture_, white_pixel);
    initialized_ = true;
    LOG_INFO(atom::log::render::Renderer2D, "Renderer2D initialized (shader root: " + shader_root.string() + ")");
    return true;
}

auto Renderer2D::IsInitialized() const -> bool {
    return initialized_;
}

auto Renderer2D::Shutdown() -> void {
    // Invalidate this pool generation first: every texture handle that is still
    // alive must stop touching its Texture* before the objects below are freed.
    // See TexturePoolState for why a handle can outlive Shutdown().
    if (texture_pool_state_)
        texture_pool_state_->alive = false;
    if (in_frame_)
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D shutdown discarded an unfinished frame");
    deferred_destroys_.clear();
    pending_uploads_.clear();
    atlases_.clear();
    fonts_.clear();
    // Layout cache entries hold glyph origins for fonts owned above; those
    // pointers die here, so the cache must go too.
    text_layout_cache_.clear();
    if (context_) {
        for (auto& texture : textures_) {
            if (texture && texture->handle_ != render::invalid_texture_2d)
                context_->DestroyTexture2D(texture->handle_);
        }
        if (sampler_ != render::invalid_sampler_2d)
            context_->DestroySampler2D(sampler_);
        if (glyph_sampler_ != render::invalid_sampler_2d)
            context_->DestroySampler2D(glyph_sampler_);
        if (nearest_sampler_ != render::invalid_sampler_2d)
            context_->DestroySampler2D(nearest_sampler_);
    }
    textures_.clear();
    ops_.clear();
    clip_stack_.clear();
    layer_stack_.clear();
    white_texture_ = nullptr;
    sampler_ = render::invalid_sampler_2d;
    glyph_sampler_ = render::invalid_sampler_2d;
    nearest_sampler_ = render::invalid_sampler_2d;
    postprocess_params_ = {};
    context_ = nullptr;
    device_ = nullptr;
    initialized_ = false;
    in_frame_ = false;
}

auto Renderer2D::BeginFrame(const float origin_x, const float origin_y, const float zoom) -> bool {
    if (!initialized_) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D::BeginFrame called before initialization");
        return false;
    }
    if (in_frame_) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D::BeginFrame called twice without EndFrame");
        return false;
    }
    if (!std::isfinite(origin_x) || !std::isfinite(origin_y) || !std::isfinite(zoom) || zoom <= 0.0f) {
        LOG_WARNING(atom::log::render::Renderer2D,
                    "Renderer2D::BeginFrame rejected non-finite origin or non-positive zoom");
        return false;
    }
    origin_x_ = origin_x;
    origin_y_ = origin_y;
    zoom_ = std::max(zoom, min_zoom);
    ops_.clear();
    clip_stack_.clear();
    layer_stack_.clear();
    current_layer_ = 0;
    in_frame_ = true;
    return true;
}

auto Renderer2D::IsInFrame() const -> bool {
    return in_frame_;
}

auto Renderer2D::EndFrame() -> bool {
    if (!initialized_ || !in_frame_ || !device_ || !context_) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D::EndFrame called without a valid active frame");
        return false;
    }
    in_frame_ = false;
    if (!clip_stack_.empty() || !layer_stack_.empty())
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D frame ended with an unbalanced clip or layer stack");
    const auto size = device_->GetOutputSize();
    output_width_ = size.GetX();
    output_height_ = size.GetY();
    if (output_width_ <= 0.0f || output_height_ <= 0.0f) {
        ops_.clear();
        return false;
    }

    // 1) Expand text ops into glyph quads (rasterizing new glyphs into atlas
    //    pages; page uploads are queued into pending_uploads_). The scratch list
    //    is retained across frames; clear() keeps its capacity.
    expanded_ops_.clear();
    if (expanded_ops_.capacity() < ops_.size() * 2 + 64)
        expanded_ops_.reserve(ops_.size() * 2 + 64);
    for (const auto& op : ops_) {
        if (op.kind == OpKind::Text)
            ExpandTextOp(op, expanded_ops_);
        else
            expanded_ops_.push_back(op);
    }
    ops_.clear();
    // A glyph page is a single GPU resource.  Upload the authoritative CPU
    // page as one image whenever it changes.  SDL_GPU's region-upload path is
    // used for ordinary images too, but using it to patch a live glyph atlas
    // has produced non-deterministic missing texels on the D3D12 backend.
    //
    // This runs only when a previously unseen glyph is rasterized, never for
    // steady-state text.  A future byte-budgeted upload queue can split this
    // safely after it owns atlas residency/versioning end-to-end.
    for (auto& atlas : atlases_) {
        for (auto& page : atlas->pages) {
            if (!page.texture)
                continue;
            if (page.needs_initial_upload || page.dirty) {
                UpdateTexture(*page.texture, page.rgba.data());
                page.needs_initial_upload = false;
                page.dirty = false;
            }
        }
    }
    std::stable_sort(expanded_ops_.begin(), expanded_ops_.end(),
                     [](const DrawOp& a, const DrawOp& b) { return a.layer < b.layer; });

    // 2) Build batched geometry into chunks (each chunk respects the backend
    //    vertex/index capacity). The chunk list is retained: a chunk that
    //    existed last frame is cleared and refilled, so its vertex/index/item
    //    buffers keep their capacity instead of growing from zero again.
    geometry_chunk_count_ = 0;
    const auto acquireChunk = [&]() -> GeometryChunk& {
        if (geometry_chunk_count_ == geometry_chunks_.size())
            geometry_chunks_.emplace_back();
        auto& chunk = geometry_chunks_[geometry_chunk_count_++];
        chunk.vertices.clear();
        chunk.indices.clear();
        chunk.items.clear();
        return chunk;
    };
    acquireChunk();

    const auto mvp = BuildViewProjection(output_width_, output_height_);

    const Texture* lastTexture = nullptr;
    render::Sampler2D lastSampler = render::invalid_sampler_2d;
    Rect lastClip{};
    bool lastClipEnabled = false;
    bool itemOpen = false;

    auto ensureRoom = [&](std::size_t extraVertices, std::size_t extraIndices) {
        const auto maxVertices = context_->GetMax2DVertices();
        const auto maxIndices = context_->GetMax2DIndices();
        auto& current = geometry_chunks_[geometry_chunk_count_ - 1];
        if (current.vertices.size() + extraVertices > maxVertices ||
            current.indices.size() + extraIndices > maxIndices) {
            acquireChunk();
            itemOpen = false; // the new chunk has no open item yet
            lastClipEnabled = false;
        }
    };

    for (const auto& op : expanded_ops_) {
        const Texture* texture = op.texture ? op.texture : white_texture_;
        const auto sampler = op.sampler != render::invalid_sampler_2d ? op.sampler : sampler_;
        const bool clipEnabled = op.has_clip;
        const Rect clip = clipEnabled ? TransformRect(op.clip) : Rect{};

        const auto beginItem = [&]() {
            const bool same = itemOpen && texture == lastTexture && sampler == lastSampler &&
                              clipEnabled == lastClipEnabled && (!clipEnabled || SameClip(clip, lastClip));
            if (same)
                return;
            itemOpen = true;
            auto& c = geometry_chunks_[geometry_chunk_count_ - 1];
            c.items.push_back(DrawItem2D{});
            auto& item = c.items.back();
            item.first_index = static_cast<uint32_t>(c.indices.size());
            // Indices are absolute within the chunk. Supplying the item's
            // first vertex here would apply the base offset a second time.
            item.vertex_offset = 0;
            item.texture = texture ? texture->handle_ : white_texture_->handle_;
            item.sampler = sampler;
            if (clipEnabled) {
                item.clip_x = clip.x;
                item.clip_y = clip.y;
                item.clip_w = clip.width;
                item.clip_h = clip.height;
            }
            lastTexture = texture;
            lastSampler = sampler;
            lastClip = clip;
            lastClipEnabled = clipEnabled;
        };

        if (op.kind == OpKind::Quad) {
            float uv0u = 0.0f, uv0v = 0.0f;
            float uv1u = 1.0f, uv1v = 1.0f;
            if (op.has_source && texture && texture->GetWidth() > 0 && texture->GetHeight() > 0) {
                const float tw = static_cast<float>(texture->GetWidth());
                const float th = static_cast<float>(texture->GetHeight());
                uv0u = op.source.x / tw;
                uv0v = op.source.y / th;
                uv1u = (op.source.x + op.source.width) / tw;
                uv1v = (op.source.y + op.source.height) / th;
            }
            // Mirroring swaps the texture coordinates, so the quad keeps its
            // winding and the destination rectangle keeps its origin. Works for
            // both an atlas sub-rect and the whole-texture 0..1 case.
            if (op.flip_x) {
                const float swapped = uv0u;
                uv0u = uv1u;
                uv1u = swapped;
            }
            if (op.flip_y) {
                const float swapped = uv0v;
                uv0v = uv1v;
                uv1v = swapped;
            }

            ensureRoom(4, 6);
            beginItem();
            // ensureRoom() may have switched chunks; rebind now.
            auto& chunk = geometry_chunks_[geometry_chunk_count_ - 1];

            const auto c = ClampColor(op.color);
            const uint32_t base = static_cast<uint32_t>(chunk.vertices.size());
            if (op.custom_quad) {
                const float us[4] = {uv0u, uv1u, uv1u, uv0u};
                const float vs[4] = {uv0v, uv0v, uv1v, uv1v};
                for (std::size_t i = 0; i < 4; ++i) {
                    chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], TransformX(op.corners[i][0]),
                                                      TransformY(op.corners[i][1]), us[i], vs[i]});
                }
            } else {
                const float x0 = TransformX(op.dst.x);
                const float y0 = TransformY(op.dst.y);
                const float x1 = TransformX(op.dst.x + op.dst.width);
                const float y1 = TransformY(op.dst.y + op.dst.height);
                chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], x0, y0, uv0u, uv0v});
                chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], x1, y0, uv1u, uv0v});
                chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], x1, y1, uv1u, uv1v});
                chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], x0, y1, uv0u, uv1v});
            }
            chunk.indices.push_back(base);
            chunk.indices.push_back(base + 1);
            chunk.indices.push_back(base + 2);
            chunk.indices.push_back(base);
            chunk.indices.push_back(base + 2);
            chunk.indices.push_back(base + 3);
            chunk.items.back().index_count =
                static_cast<uint32_t>(chunk.indices.size()) - chunk.items.back().first_index;
        } else if (op.kind == OpKind::Circle) {
            const uint32_t segments = std::max<uint32_t>(op.segments, 3u);
            ensureRoom(segments + 2, segments * 3);
            beginItem();
            // ensureRoom() may have switched chunks; rebind now.
            auto& chunk = geometry_chunks_[geometry_chunk_count_ - 1];
            const auto c = ClampColor(op.color);
            const float cx = TransformX(op.center_x);
            const float cy = TransformY(op.center_y);
            const float radius = op.radius * zoom_;
            const uint32_t base = static_cast<uint32_t>(chunk.vertices.size());
            chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], cx, cy, 0.0f, 0.0f});
            for (uint32_t i = 0; i <= segments; ++i) {
                const float angle = two_pi * static_cast<float>(i) / static_cast<float>(segments);
                chunk.vertices.push_back(Vertex2D{c[0], c[1], c[2], c[3], cx + std::cos(angle) * radius,
                                                  cy + std::sin(angle) * radius, 0.0f, 0.0f});
            }
            for (uint32_t i = 0; i < segments; ++i) {
                chunk.indices.push_back(base);
                chunk.indices.push_back(base + i + 1);
                chunk.indices.push_back(base + i + 2);
            }
            chunk.items.back().index_count =
                static_cast<uint32_t>(chunk.indices.size()) - chunk.items.back().first_index;
        }
    }

    // Drop trailing empty items.
    for (std::size_t i = 0; i < geometry_chunk_count_; ++i) {
        auto& chunk = geometry_chunks_[i];
        std::erase_if(chunk.items, [](const DrawItem2D& item) { return item.index_count == 0; });
    }

    // 3) Push all pending uploads (user textures + dirty glyph pages), then
    //    submit every chunk. Uploads run before the first render pass.
    context_->SetPostProcess2D(postprocess_params_);
    bool success = true;
    for (auto upload = pending_uploads_.begin(); upload != pending_uploads_.end();) {
        const auto& data = upload->second;
        if (context_->UpdateTexture2DRegion(data.handle, data.x, data.y, data.width, data.height, data.rgba.data(),
                                            data.pitch_bytes)) {
            upload = pending_uploads_.erase(upload);
        } else {
            LOG_ERROR(atom::log::render::Renderer2D,
                      "Renderer2D failed to upload texture handle " + std::to_string(upload->first));
            success = false;
            ++upload;
        }
    }

    RenderGraph graph{};
    std::vector<RenderPassId> draw_passes{};
    draw_passes.reserve(geometry_chunk_count_);
    for (std::size_t chunk_index = 0; chunk_index < geometry_chunk_count_; ++chunk_index) {
        const auto* chunk = &geometry_chunks_[chunk_index];
        if (chunk->vertices.empty() || chunk->indices.empty() || chunk->items.empty())
            continue;
        draw_passes.push_back(
            graph.AddPass(RenderPassDesc{"Renderer2D chunk " + std::to_string(chunk_index), {}}, [&, chunk]() {
                Render2DFrame frame{};
                frame.view_projection = mvp.data();
                frame.vertices = chunk->vertices.data();
                frame.vertex_count = static_cast<uint32_t>(chunk->vertices.size());
                frame.indices = chunk->indices.data();
                frame.index_count = static_cast<uint32_t>(chunk->indices.size());
                frame.items = chunk->items.data();
                frame.item_count = static_cast<uint32_t>(chunk->items.size());
                if (!context_->Submit2DFrame(frame)) {
                    success = false;
                }
                return true; // keep resolve pass running to release backend state
            }));
    }
    const auto resolve_pass = graph.AddPass(RenderPassDesc{"Renderer2D resolve", draw_passes}, [&]() {
        if (!context_->ResolvePostProcess2D())
            success = false;
        return true;
    });
    if (resolve_pass == invalid_render_pass)
        success = false;
    if (!graph.Execute())
        success = false;
    return success;
}

auto Renderer2D::SetPostProcess(const PostProcessParams& params) -> void {
    PostProcess2DParams backendParams{};
    backendParams.effect = params.effect;
    backendParams.has_region = params.has_region;
    backendParams.region = ToRenderRect(params.region);
    backendParams.corner_radius = params.corner_radius;
    backendParams.feather = params.feather;
    backendParams.amount = params.amount;
    backendParams.scanline = params.scanline;
    backendParams.noise = params.noise;
    backendParams.progress = params.progress;
    backendParams.intensity = params.intensity;
    backendParams.time = params.time;
    backendParams.direction = params.direction;
    ApplyPostProcess(backendParams);
}

auto Renderer2D::ApplyPostProcess(const PostProcess2DParams& params) -> void {
    postprocess_params_ = params;
    if (postprocess_params_.has_region &&
        (!std::isfinite(postprocess_params_.region.x) || !std::isfinite(postprocess_params_.region.y) ||
         !std::isfinite(postprocess_params_.region.width) || !std::isfinite(postprocess_params_.region.height) ||
         postprocess_params_.region.width <= 0.0f || postprocess_params_.region.height <= 0.0f)) {
        postprocess_params_.has_region = false;
    }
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
    // clamp(NaN) returns NaN (both comparisons are false), so the finite check
    // has to come first — the same trap the other fields above avoid by using
    // std::max(0.0f, x), whose argument order makes NaN collapse to 0.
    if (!std::isfinite(postprocess_params_.progress))
        postprocess_params_.progress = 0.0f;
    postprocess_params_.amount = std::max(0.0f, postprocess_params_.amount);
    postprocess_params_.scanline = std::max(0.0f, postprocess_params_.scanline);
    postprocess_params_.noise = std::max(0.0f, postprocess_params_.noise);
    postprocess_params_.progress = std::clamp(postprocess_params_.progress, 0.0f, 1.0f);
    postprocess_params_.intensity = std::max(0.0f, postprocess_params_.intensity);
    // Region shape follows the same radius contract as DrawCircle.
    postprocess_params_.corner_radius = atom::numeric::SanitizeRadius(postprocess_params_.corner_radius);
    postprocess_params_.feather = atom::numeric::SanitizeRadius(postprocess_params_.feather);
}

// --- resources ---------------------------------------------------------------

auto Renderer2D::CreateTexture(const uint32_t width, const uint32_t height, const void* rgba) -> Texture* {
    if (!context_)
        return nullptr;
    // Numeric contract (ARCH-006): reject dimensions whose RGBA upload size
    // overflows std::size_t, and anything beyond the engine's texture ceiling.
    if (!atom::numeric::IsValidTextureSize(width, height)) {
        LOG_ERROR(atom::log::render::Renderer2D,
                  "Renderer2D rejected texture size " + std::to_string(width) + "x" + std::to_string(height) +
                      " (limit " + std::to_string(atom::numeric::max_texture_dimension) + " per axis)");
        return nullptr;
    }
    auto texture = std::make_unique<Texture>();
    texture->owner_ = this;
    texture->handle_ = context_->CreateTexture2D(width, height);
    if (texture->handle_ == render::invalid_texture_2d)
        return nullptr;
    texture->width_ = width;
    texture->height_ = height;
    auto* result = texture.get();
    textures_.push_back(std::move(texture));
    if (rgba)
        UpdateTexture(*result, rgba);
    LOG_DEBUG(atom::log::render::Renderer2D,
              "Renderer2D created texture " + std::to_string(width) + "x" + std::to_string(height));
    return result;
}

auto Renderer2D::UpdateTexture(Texture& texture, const void* rgba) -> void {
    if (!context_ || texture.owner_ != this || texture.handle_ == render::invalid_texture_2d || !rgba)
        return;
    const auto count = static_cast<std::size_t>(texture.width_) * texture.height_ * 4u;
    auto& pending = pending_uploads_[texture.handle_];
    pending.handle = texture.handle_;
    pending.x = 0;
    pending.y = 0;
    pending.width = texture.width_;
    pending.height = texture.height_;
    pending.pitch_bytes = texture.width_ * 4u;
    pending.rgba.assign(static_cast<const uint8_t*>(rgba), static_cast<const uint8_t*>(rgba) + count);
}

auto Renderer2D::DestroyTexture(Texture& texture) -> void {
    if (in_frame_) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D::DestroyTexture ignored during an active frame");
        return;
    }
    if (texture.owner_ != this) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D refused to destroy a texture owned by another renderer");
        return;
    }
    const bool wasWhiteTexture = white_texture_ == &texture;
    if (context_ && texture.handle_ != render::invalid_texture_2d)
        context_->DestroyTexture2D(texture.handle_);
    pending_uploads_.erase(texture.handle_);
    texture.handle_ = render::invalid_texture_2d;
    texture.owner_ = nullptr;
    std::erase_if(textures_, [&texture](const std::unique_ptr<Texture>& entry) { return entry.get() == &texture; });
    std::erase(deferred_destroys_, &texture);
    if (wasWhiteTexture)
        white_texture_ = nullptr;
}

auto Renderer2D::EnqueueDeferredTextureDestroy(Texture* texture) -> void {
    if (!texture || texture->owner_ != this)
        return;
    if (std::ranges::find(deferred_destroys_, texture) == deferred_destroys_.end())
        deferred_destroys_.push_back(texture);
}

auto Renderer2D::FlushDeferredTextureDestroys() -> void {
    if (deferred_destroys_.empty())
        return;
    if (in_frame_) {
        LOG_WARNING(atom::log::render::Renderer2D,
                    "Renderer2D::FlushDeferredTextureDestroys skipped during an active frame");
        return;
    }
    // DestroyTexture mutates deferred_destroys_, so swap first.
    std::vector<Texture*> pending{};
    pending.swap(deferred_destroys_);
    for (Texture* texture : pending) {
        if (texture)
            DestroyTexture(*texture);
    }
}

auto Renderer2D::LoadFontFromMemory(std::span<const std::byte> font_data) -> Font* {
    auto font = Font::CreateFromMemory(font_data);
    if (!font) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D rejected empty, invalid, or unsupported font data");
        return nullptr;
    }
    auto* result = font.get();
    fonts_.push_back(std::move(font));
    LOG_INFO(atom::log::render::Renderer2D,
             "Renderer2D loaded font data (bytes=" + std::to_string(font_data.size()) + ")");
    return result;
}

auto Renderer2D::LoadFallbackFont() -> Font* {
    const auto path = atom::platform::SystemFont::FindEnglishFallback();
    if (path.empty()) {
        LOG_WARNING(atom::log::render::Renderer2D,
                    "Renderer2D found no English system fallback font; load a custom font for text");
        return nullptr;
    }
    const auto bytes = atom::platform::SystemFont::LoadEnglishFallback();
    if (bytes.empty()) {
        LOG_WARNING(atom::log::render::Renderer2D,
                    "Renderer2D could not read the English system fallback font: " + atom::PathToUtf8(path));
        return nullptr;
    }
    LOG_INFO(atom::log::render::Renderer2D, "Renderer2D fallback font: " + atom::PathToUtf8(path));
    return LoadFontFromMemory(bytes);
}

auto Renderer2D::LoadFont(const fs::AssetPath& path) -> Font* {
    std::unique_ptr<fs::IFile> file;
    const auto opened = fs::Vfs::GetInstance().OpenRead(path, file);
    if (opened != fs::Result::Success) {
        LOG_ERROR(atom::log::render::Renderer2D, fs::ToError(opened, "OpenRead", path.String()).Message());
        return nullptr;
    }
    std::vector<std::byte> bytes;
    const auto read = fs::ReadAll(*file, bytes);
    if (read != fs::Result::Success) {
        LOG_ERROR(atom::log::render::Renderer2D, fs::ToError(read, "ReadAll", path.String()).Message());
        return nullptr;
    }
    LOG_INFO(atom::log::render::Renderer2D, "Renderer2D loading font URI: " + std::string{path.String()});
    return LoadFontFromMemory(bytes);
}

auto Renderer2D::LoadFontFromFile(const std::filesystem::path& path) -> Font* {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D font file not found: " + atom::PathToUtf8(path));
        return nullptr;
    }
    const auto root = path.has_parent_path() ? path.parent_path() : std::filesystem::current_path(error);
    if (error) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D could not resolve the font directory: " +
                                                    atom::PathToUtf8(path));
        return nullptr;
    }
    std::unique_ptr<fs::NativeFileSystem> backend;
    if (fs::NativeFileSystem::Create("font", atom::PathToUtf8(root), backend) != fs::Result::Success || !backend) {
        LOG_ERROR(atom::log::render::Renderer2D, "Renderer2D could not open the font directory: " +
                                                    atom::PathToUtf8(root));
        return nullptr;
    }
    const auto uri = fs::AssetPath::Parse("font://" + atom::PathToUtf8(path.filename()));
    if (!uri) {
        LOG_ERROR(atom::log::render::Renderer2D, uri.error().Message());
        return nullptr;
    }
    std::unique_ptr<fs::IFile> file;
    const auto opened = backend->OpenRead(*uri, file);
    if (opened != fs::Result::Success) {
        LOG_ERROR(atom::log::render::Renderer2D, fs::ToError(opened, "OpenRead", uri->String()).Message());
        return nullptr;
    }
    std::vector<std::byte> bytes;
    const auto read = fs::ReadAll(*file, bytes);
    if (read != fs::Result::Success) {
        LOG_ERROR(atom::log::render::Renderer2D, fs::ToError(read, "ReadAll", uri->String()).Message());
        return nullptr;
    }
    LOG_INFO(atom::log::render::Renderer2D, "Renderer2D loading font file: " + atom::PathToUtf8(path));
    return LoadFontFromMemory(bytes);
}

auto Renderer2D::DestroyFont(Font* font) -> void {
    if (!font)
        return;
    if (in_frame_) {
        LOG_WARNING(atom::log::render::Renderer2D, "Renderer2D::DestroyFont ignored during an active frame");
        return;
    }
    for (const auto& atlas : atlases_) {
        if (atlas->font != font)
            continue;
        for (const auto& page : atlas->pages) {
            if (page.texture)
                DestroyTexture(*page.texture);
        }
    }
    std::erase_if(atlases_, [font](const std::unique_ptr<GlyphAtlas>& atlas) { return atlas->font == font; });
    std::erase_if(fonts_, [font](const std::unique_ptr<Font>& owned) { return owned.get() == font; });
}

auto Renderer2D::GetWhiteTexture() const -> Texture* {
    return white_texture_;
}

// --- recording ---------------------------------------------------------------

auto Renderer2D::DrawTexture(const Texture& texture, const algo::Rect& dst, const Color& tint, const algo::Rect* source,
                             const bool flip_x, const bool flip_y, const render::Filter2D filter,
                             const float rotation_radians) -> void {
    if (!in_frame_ || texture.owner_ != this || texture.handle_ == render::invalid_texture_2d) {
        LOG_WARNING(atom::log::render::Renderer2D,
                    "DrawTexture rejected: in_frame=" + std::to_string(in_frame_) +
                        " owner_match=" + std::to_string(texture.owner_ == this) +
                        " valid_handle=" + std::to_string(texture.handle_ != render::invalid_texture_2d));
        return;
    }
    // Numeric contract (ARCH-006): every quad (DrawTexture, DrawRect and the
    // outline/line helpers that funnel through here) must have finite geometry,
    // otherwise the vertex stream carries NaN into the GPU.
    if (!std::isfinite(dst.x) || !std::isfinite(dst.y) || !std::isfinite(dst.width) || !std::isfinite(dst.height) ||
        !std::isfinite(rotation_radians))
        return;
    if (source != nullptr &&
        (!std::isfinite(source->x) || !std::isfinite(source->y) || !std::isfinite(source->width) ||
         !std::isfinite(source->height)))
        return;
    DrawOp op{};
    op.layer = current_layer_;
    op.clip = clip_stack_.empty() ? Rect{} : clip_stack_.back();
    op.has_clip = !clip_stack_.empty();
    op.color = tint;
    op.texture = &texture;
    op.dst = ToRenderRect(dst);
    op.flip_x = flip_x;
    op.flip_y = flip_y;
    if (rotation_radians != 0.0f) {
        const float half_width = dst.width * 0.5f;
        const float half_height = dst.height * 0.5f;
        const float cx = dst.x + half_width;
        const float cy = dst.y + half_height;
        const float cosine = std::cos(rotation_radians);
        const float sine = std::sin(rotation_radians);
        const auto corner = [&](float dx, float dy) -> std::array<float, 2> {
            return {cx + dx * cosine - dy * sine, cy + dx * sine + dy * cosine};
        };
        op.custom_quad = true;
        op.corners = {corner(-half_width, -half_height), corner(half_width, -half_height),
                      corner(half_width, half_height), corner(-half_width, half_height)};
        for (const auto& position : op.corners) {
            if (!std::isfinite(position[0]) || !std::isfinite(position[1]))
                return;
        }
    }
    // An invalid op sampler means "use the default sampler", which is what the linear
    // path has always done; only Nearest needs an explicit one.
    if (filter == render::Filter2D::Nearest)
        op.sampler = nearest_sampler_;
    if (source) {
        op.source = ToRenderRect(*source);
        op.has_source = true;
    }
    ops_.push_back(std::move(op));
}

auto Renderer2D::DrawRect(const algo::Rect& rect, const Color& color) -> void {
    if (!white_texture_)
        return;
    DrawTexture(*white_texture_, rect, color, nullptr);
}

auto Renderer2D::DrawRectOutline(const algo::Rect& rect, const Color& color, const float thickness) -> void {
    // Numeric contract (ARCH-006): std::max(NaN, 0.0f) returns NaN, so a
    // non-finite thickness would slip through the `t <= 0` guard and produce NaN
    // geometry. Validate the rectangle too, for the same reason.
    if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.width) ||
        !std::isfinite(rect.height) || !std::isfinite(thickness))
        return;
    const float t = std::max(thickness, 0.0f);
    if (t <= 0.0f)
        return;
    DrawRect(algo::Rect{rect.x, rect.y, rect.width, t}, color);
    DrawRect(algo::Rect{rect.x, rect.y + rect.height - t, rect.width, t}, color);
    DrawRect(algo::Rect{rect.x, rect.y + t, t, std::max(rect.height - 2.0f * t, 0.0f)}, color);
    DrawRect(algo::Rect{rect.x + rect.width - t, rect.y + t, t, std::max(rect.height - 2.0f * t, 0.0f)}, color);
}

auto Renderer2D::DrawCircle(const algo::Circle2& circle, const Color& color, const uint32_t segments) -> void {
    DrawCircle(circle.center.GetX(), circle.center.GetY(), circle.radius, color, segments);
}

auto Renderer2D::DrawCircle(const float center_x, const float center_y, const float radius, const Color& color,
                            const uint32_t segments) -> void {
    // Numeric contract (ARCH-006): a non-finite or out-of-range radius would
    // tessellate into NaN vertices instead of simply not drawing.
    if (!in_frame_ || !atom::numeric::IsValidRadius(radius) || !std::isfinite(center_x) ||
        !std::isfinite(center_y))
        return;
    DrawOp op{};
    op.kind = OpKind::Circle;
    op.layer = current_layer_;
    op.clip = clip_stack_.empty() ? Rect{} : clip_stack_.back();
    op.has_clip = !clip_stack_.empty();
    op.color = color;
    op.center_x = center_x;
    op.center_y = center_y;
    op.radius = radius;
    op.segments = segments == 0 ? 36u : std::clamp<uint32_t>(segments, 3u, 256u);
    ops_.push_back(std::move(op));
}

auto Renderer2D::DrawLine(const float x0, const float y0, const float x1, const float y1, const Color& color,
                          const float thickness) -> void {
    // Numeric contract (ARCH-006): a non-finite endpoint makes `length` NaN, so
    // the `length <= 0` guard below would pass and NaN corners would be pushed.
    if (!in_frame_ || !white_texture_ || !std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) ||
        !std::isfinite(y1) || !std::isfinite(thickness) || thickness <= 0.0f)
        return;
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (length <= 0.0f)
        return;
    const float half = std::max(thickness, 0.0f) * 0.5f;
    const float nx = -dy / length * half;
    const float ny = dx / length * half;
    DrawOp op{};
    op.layer = current_layer_;
    op.clip = clip_stack_.empty() ? Rect{} : clip_stack_.back();
    op.has_clip = !clip_stack_.empty();
    op.color = color;
    op.texture = white_texture_;
    op.custom_quad = true;
    op.corners = {{
        {{x0 + nx, y0 + ny}},
        {{x1 + nx, y1 + ny}},
        {{x1 - nx, y1 - ny}},
        {{x0 - nx, y0 - ny}},
    }};
    ops_.push_back(std::move(op));
}

auto Renderer2D::DrawText(const Font& font, const std::string_view text, const float x, const float y,
                          const Color& color, const float size_px, const float max_width) -> void {
    if (!in_frame_ || text.empty() || !font.IsValid() || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(size_px) || !std::isfinite(max_width) || size_px <= 0.0f || size_px > max_text_size ||
        max_width < 0.0f)
        return;
    DrawOp op{};
    op.kind = OpKind::Text;
    op.layer = current_layer_;
    op.clip = clip_stack_.empty() ? Rect{} : clip_stack_.back();
    op.has_clip = !clip_stack_.empty();
    op.color = color;
    op.font = &font;
    op.size_px = size_px;
    op.max_width = max_width;
    op.text.assign(text);
    op.dst = Rect{x, y, 0.0f, 0.0f};
    ops_.push_back(std::move(op));
}

auto Renderer2D::MeasureText(const Font& font, const std::string_view text, const float size_px,
                             const float max_width) const -> TextSize {
    if (text.empty() || !font.IsValid() || !std::isfinite(size_px) || !std::isfinite(max_width) ||
        size_px <= 0.0f || size_px > max_text_size || max_width < 0.0f)
        return {};
    const auto& layout = GetOrLayoutText(font, text, size_px, max_width);
    return {layout.width, layout.height};
}

auto Renderer2D::GetOrLayoutText(const Font& font, const std::string_view text, const float size_px,
                                 const float max_width) const -> const TextLayoutResult& {
    TextLayoutKey key{&font, size_px, max_width, std::string{text}};
    if (const auto it = text_layout_cache_.find(key); it != text_layout_cache_.end())
        return it->second;

    // Miss: lay out relative to origin and reuse it for both draw and measure.
    auto result = LayoutText(font, text, size_px, max_width, 0.0f, 0.0f);
    // Keep the cache bounded: a fresh clear is cheap and a typical static-UI
    // working set is only a handful of entries, so simple full eviction is
    // enough rather than a real LRU. (Superseded by the explicit TextLayout
    // object on the TextShaper/TextLayout roadmap.)
    if (text_layout_cache_.size() >= text_layout_cache_capacity)
        text_layout_cache_.clear();
    const auto [it, inserted] = text_layout_cache_.emplace(std::move(key), std::move(result));
    return it->second;
}

auto Renderer2D::PushClip(const algo::Rect& rect) -> void {
    if (!in_frame_)
        return;
    const Rect renderRect = ToRenderRect(rect);
    if (clip_stack_.empty()) {
        clip_stack_.push_back(renderRect);
        return;
    }
    const auto& parent = clip_stack_.back();
    const float left = std::max(parent.x, renderRect.x);
    const float top = std::max(parent.y, renderRect.y);
    const float right = std::min(parent.x + parent.width, renderRect.x + renderRect.width);
    const float bottom = std::min(parent.y + parent.height, renderRect.y + renderRect.height);
    clip_stack_.push_back(Rect{left, top, std::max(right - left, 0.0f), std::max(bottom - top, 0.0f)});
}
auto Renderer2D::PopClip() -> void {
    if (in_frame_ && !clip_stack_.empty())
        clip_stack_.pop_back();
}
auto Renderer2D::PushLayer(const int32_t layer) -> void {
    if (!in_frame_)
        return;
    layer_stack_.push_back(current_layer_);
    current_layer_ = layer;
}
auto Renderer2D::PopLayer() -> void {
    if (in_frame_ && !layer_stack_.empty()) {
        current_layer_ = layer_stack_.back();
        layer_stack_.pop_back();
    }
}

// --- internals ---------------------------------------------------------------

auto Renderer2D::TransformX(const float x) const -> float {
    return (x - origin_x_) * zoom_;
}
auto Renderer2D::TransformY(const float y) const -> float {
    return (y - origin_y_) * zoom_;
}
auto Renderer2D::TransformRect(const Rect& world) const -> Rect {
    return Rect{TransformX(world.x), TransformY(world.y), world.width * zoom_, world.height * zoom_};
}

auto Renderer2D::BuildViewProjection(const float out_width, const float out_height) const -> std::array<float, 16> {
    std::array<float, 16> m{};
    if (out_width <= 0.0f || out_height <= 0.0f)
        return m;
    // Pixel (top-left origin, y-down) -> NDC: x = 2x/w - 1, y = 1 - 2y/h.
    // Column-major storage: element (row r, col c) lives at c * 4 + r, so the
    // translation column (c = 3) occupies indices 12..15.
    m[0 * 4 + 0] = 2.0f / out_width;
    m[1 * 4 + 1] = -2.0f / out_height;
    m[3 * 4 + 0] = -1.0f;
    m[3 * 4 + 1] = 1.0f;
    m[2 * 4 + 2] = 1.0f;
    m[3 * 4 + 3] = 1.0f;
    return m;
}

auto Renderer2D::EnsureGlyph(GlyphAtlas& atlas, const uint32_t codepoint) -> const AtlasGlyph* {
    const auto existing = atlas.glyphs.find(codepoint);
    if (existing != atlas.glyphs.end())
        return &existing->second;

    AtlasGlyph glyph{};
    if (!atlas.font || !atlas.font->IsValid()) {
        glyph.width = 0;
        glyph.height = 0;
        return &atlas.glyphs.emplace(codepoint, glyph).first->second;
    }

    const bool hasGlyph = atlas.font->HasGlyph(codepoint);
    if (!hasGlyph) {
        LOG_DEBUG(atom::log::render::Renderer2D,
                  "Glyph U+" + std::to_string(codepoint) + " is unavailable; using the font .notdef glyph");
    }

    RasterizedGlyph raster{};
    const bool rasterized = atlas.font->Rasterize(hasGlyph ? codepoint : 0, atlas.scale, raster);
    glyph.width = rasterized ? raster.width : 0;
    glyph.height = rasterized ? raster.height : 0;
    glyph.offset_x = rasterized ? raster.offset_x : 0;
    glyph.offset_y = rasterized ? raster.offset_y : 0;
    if (glyph.width == 0 || glyph.height == 0) {
        glyph.u = 0;
        glyph.v = 0;
        return &atlas.glyphs.emplace(codepoint, glyph).first->second;
    }

    const int gw = static_cast<int>(glyph.width) + glyph_padding;
    const int gh = static_cast<int>(glyph.height) + glyph_padding;
    if (gw > static_cast<int>(page_size) || gh > static_cast<int>(page_size)) {
        LOG_WARNING(atom::log::render::Renderer2D, "Glyph U+" + std::to_string(codepoint) + " at atlas size " +
                                                       std::to_string(atlas.size_px) + " exceeds the " +
                                                       std::to_string(page_size) + "px atlas page");
        return &atlas.glyphs.emplace(codepoint, glyph).first->second;
    }
    std::size_t pageIndex = atlas.pages.size();
    for (std::size_t i = 0; i < atlas.pages.size(); ++i) {
        int candidateX = atlas.pages[i].cursor_x;
        int candidateY = atlas.pages[i].cursor_y;
        if (candidateX + gw > static_cast<int>(atlas.pages[i].size)) {
            candidateX = 1;
            candidateY += atlas.pages[i].row_height;
        }
        if (candidateX + gw <= static_cast<int>(atlas.pages[i].size) &&
            candidateY + gh <= static_cast<int>(atlas.pages[i].size)) {
            pageIndex = i;
            break;
        }
    }
    if (pageIndex == atlas.pages.size()) {
        GlyphPage page{};
        page.size = page_size;
        page.texture = CreateTexture(page_size, page_size, nullptr);
        if (!page.texture)
            return &atlas.glyphs.emplace(codepoint, glyph).first->second;
        page.rgba.assign(static_cast<std::size_t>(page_size) * page_size * 4u, 0);
        atlas.pages.push_back(std::move(page));
        pageIndex = atlas.pages.size() - 1;
    }
    auto& page = atlas.pages[pageIndex];
    if (page.cursor_x + gw > static_cast<int>(page.size)) {
        page.cursor_x = 1;
        page.cursor_y += page.row_height;
        page.row_height = 0;
    }
    if (page.cursor_y + gh > static_cast<int>(page.size)) {
        LOG_WARNING(atom::log::render::Renderer2D, "Glyph U+" + std::to_string(codepoint) +
                                                       " could not be packed into a " + std::to_string(page.size) +
                                                       "px atlas page");
        return &atlas.glyphs.emplace(codepoint, glyph).first->second;
    }

    glyph.page = static_cast<uint32_t>(pageIndex);
    glyph.u = static_cast<uint32_t>(page.cursor_x);
    glyph.v = static_cast<uint32_t>(page.cursor_y);

    const auto* src = raster.rgba.data();
    const std::size_t rowBytes = static_cast<std::size_t>(page.size) * 4u;
    for (uint32_t row = 0; row < glyph.height; ++row) {
        std::memcpy(page.rgba.data() + (static_cast<std::size_t>(page.cursor_y) + row) * rowBytes +
                        static_cast<std::size_t>(page.cursor_x) * 4u,
                    src + static_cast<std::size_t>(row) * glyph.width * 4u, static_cast<std::size_t>(glyph.width) * 4u);
    }
    page.cursor_x += gw;
    page.row_height = std::max(page.row_height, gh);
    page.dirty = true;
    return &atlas.glyphs.emplace(codepoint, glyph).first->second;
}

auto Renderer2D::ExpandTextOp(const DrawOp& op, std::vector<DrawOp>& expanded) -> void {
    if (!op.font || !op.font->IsValid())
        return;
    const float atlasSize = QuantizeAtlasSize(op.size_px);

    auto atlasIt = std::find_if(atlases_.begin(), atlases_.end(), [&](const std::unique_ptr<GlyphAtlas>& atlas) {
        return atlas->font == op.font && atlas->size_px == atlasSize;
    });
    GlyphAtlas* atlas = nullptr;
    if (atlasIt != atlases_.end()) {
        atlas = atlasIt->get();
    } else {
        auto created = std::make_unique<GlyphAtlas>();
        created->font = op.font;
        created->size_px = atlasSize;
        created->scale = op.font->ScaleForPixelHeight(atlasSize);
        atlas = created.get();
        atlases_.push_back(std::move(created));
    }

    const auto metrics = op.font->MetricsForPixelHeight(atlasSize);

    // Text inherits the active scissor, but a glyph may ink outside its pen
    // origin (side bearing) and the backend rounds scissor edges to whole
    // pixels. Widen the clip by the glyph-padding inset so the first/last glyph
    // of a clipped run is never shaved off. Graphics ops keep the exact clip.
    const Rect text_clip = op.has_clip ? ExpandClipForBearing(op.clip) : Rect{};

    // Layout is shared with MeasureText (and cached per font/text/size/wrap):
    // identical glyph origins, identical wrap decisions, so a measurement can
    // never disagree with what is drawn. The cached origins are relative to
    // (0,0), so the draw position is added here.
    const auto& layout = GetOrLayoutText(*op.font, op.text, op.size_px, op.max_width);
    for (const auto& run : layout.glyphs) {
        const AtlasGlyph* glyph = EnsureGlyph(*atlas, run.codepoint);
        if (glyph && glyph->width != 0 && glyph->height != 0 && glyph->page < atlas->pages.size()) {
            const auto& page = atlas->pages[glyph->page];
            DrawOp quad{};
            quad.layer = op.layer;
            quad.sampler = glyph_sampler_;
            quad.clip = text_clip;
            quad.has_clip = op.has_clip;
            quad.color = op.color;
            quad.texture = page.texture;
            quad.dst = Rect{op.dst.x + run.x + static_cast<float>(glyph->offset_x),
                            op.dst.y + run.y + metrics.ascent + static_cast<float>(glyph->offset_y),
                            static_cast<float>(glyph->width), static_cast<float>(glyph->height)};
            // Source and destination both span the full bitmap. At unit scale
            // pixel centers align with texel centers, including one-pixel strokes.
            quad.source = Rect{static_cast<float>(glyph->u), static_cast<float>(glyph->v),
                               static_cast<float>(glyph->width), static_cast<float>(glyph->height)};
            quad.has_source = true;
            expanded.push_back(std::move(quad));
        }
    }
}

} // namespace atom::render
