#include "PromenadeAssets.hpp"
#include "PromenadeScreen.hpp"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>
#include <vector>

#include <Atom/Core/Concurrency/JobSystem.hpp>
#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Resources/Media/Image/ImageBatchDecoder.hpp>
#include <Atom/Presentation/Render/Scene2D/Scene2DRenderer.hpp>

#include "PromenadeConfig.hpp"

namespace homeless {

namespace {

constexpr std::array scene_textures{waterfront_uri, street_uri, walker_uri, pedestrian_uri,
                                    car_uri,        snow_uri,   breath_uri};

auto ReadImage(std::string_view uri) -> atom::image::DecodedImage {
    return atom::image::ImageBatchDecoder::Decode(std::string(uri)).value_or(atom::image::DecodedImage{});
}

} // namespace

struct PromenadeAssets::Data {
        std::array<atom::image::DecodedImage, scene_textures.size()> textures;
        WaterReflection water;
        OverlayFonts interface_fonts;
};

PromenadeAssets::PromenadeAssets() : data_(std::make_shared<Data>()) {
    auto& scheduler = atom::job::JobSystem::GetInstance();
    jobs_.reserve(scene_textures.size() + 2);
    for (std::size_t i = 0; i < scene_textures.size(); ++i) {
        const auto uri = scene_textures[i];
        jobs_.push_back(
            scheduler.ScheduleOrRun("Homeless texture: " + std::string(uri.substr(uri.find_last_of('/') + 1)),
                                    [data = data_, i, uri] { data->textures[i] = ReadImage(uri); }));
    }
    jobs_.push_back(scheduler.ScheduleOrRun("Homeless: water reflection mask", [data = data_] {
        data->water = WaterReflection::Load("res://Textures/WaterfrontMask.png");
    }));
    jobs_.push_back(scheduler.ScheduleOrRun("Homeless: interface fonts",
                                            [data = data_] { data->interface_fonts = GameOverlay::ReadFonts(); }));
}

auto PromenadeAssets::IsReady() const -> bool {
    return std::ranges::all_of(jobs_, [](const auto& handle) { return !handle.IsValid() || handle.IsComplete(); });
}

auto PromenadeScreen::Create(atom::render::IRenderDevice& device, const std::filesystem::path& directory,
                             bool& render_failed, PromenadeAssets& prepared) -> std::unique_ptr<PromenadeScreen> {
    if (!prepared.IsReady())
        return {};

    auto world = atom::ecs::EntityWorld::Create();
    if (!world) {
        LOG_ERROR(atom::log::core::Screen, world.error().Message());
        return {};
    }
    auto screen = std::unique_ptr<PromenadeScreen>(
        new PromenadeScreen(std::move(*world), render_failed, atom::random::Rng::FromEntropy()));
    auto& assets = *prepared.data_;
    const bool renderer_ready = screen->renderer_.Initialize(device, directory / "Shaders");
    const bool overlay_ready = renderer_ready && screen->overlay_.Load(assets.interface_fonts, directory / "Music");
    if (!renderer_ready || !overlay_ready) {
        LOG_ERROR(atom::log::render::Renderer2D, "Cannot initialize Homeless Renderer2D or interface font");
        return {};
    }

    // Upload on the render thread. Keep these handles alive while the scene
    // resolver adopts the same cached textures.
    std::array<atom::render::resources::TextureHandle, scene_textures.size()> preloaded;
    for (std::size_t i = 0; i < scene_textures.size(); ++i)
        preloaded[i] = screen->cache_.AcquireFromDecodedImage(scene_textures[i], assets.textures[i]);

    if (!std::ranges::all_of(preloaded, &atom::render::resources::TextureHandle::IsValid)) {
        LOG_ERROR(atom::log::asset::Resource, "Cannot load Homeless scene textures");
        return {};
    }
    screen->waterfront_ = screen->textures_.Resolve(waterfront_uri);
    screen->street_ = screen->textures_.Resolve(street_uri);
    const auto* walker = screen->textures_.Resolve(walker_uri);
    const auto* pedestrians = screen->textures_.Resolve(pedestrian_uri);
    const auto* traffic = screen->textures_.Resolve(car_uri);
    if (screen->waterfront_)
        screen->world_width_ = static_cast<float>(screen->waterfront_->GetWidth());
    // Both areas share the same road, traffic simulation and camera extent.
    if (!screen->waterfront_ || !screen->street_ || !walker || !pedestrians || !traffic ||
        screen->world_width_ < scene_width || screen->waterfront_->GetHeight() != scene_height ||
        screen->street_->GetHeight() != scene_height ||
        screen->street_->GetWidth() != screen->waterfront_->GetWidth() || walker->GetWidth() != 256 ||
        walker->GetHeight() != 46 || traffic->GetWidth() != 432 || traffic->GetHeight() != 32 ||
        pedestrians->GetWidth() != Pedestrians::frame_width * Pedestrians::frame_count ||
        pedestrians->GetHeight() != Pedestrians::frame_height * Pedestrians::outfit_count * Pedestrians::color_count ||
        !assets.water.Matches(screen->waterfront_->GetWidth(), screen->waterfront_->GetHeight()) ||
        !screen->SetUpWorld()) {
        LOG_ERROR(atom::log::asset::Resource,
                  "Cannot load Homeless scenes. Check the texture dimensions and water mask.");
        return {};
    }
    screen->water_ = std::move(assets.water);
    // Start with snowfall already distributed down the screen.
    for (int step = 0; step < 600; ++step) {
        (void)atom::render::scene2d::Scene2DRenderer::SnapshotTransforms(*screen->world_);
        screen->UpdateWeather(1.0f / 60.0f);
        screen->StepTraffic(1.0f / 60.0f);
    }
    return screen;
}

} // namespace homeless
