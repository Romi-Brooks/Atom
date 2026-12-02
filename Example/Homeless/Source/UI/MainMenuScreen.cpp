#include "MainMenuScreen.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <Atom/Core/Concurrency/JobSystem.hpp>
#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Platform/Window/RenderWindow.hpp>
#include <Atom/Resources/Filesystem/Vfs.hpp>
#include <Atom/Resources/Media/Image/ImageBatchDecoder.hpp>
#include <Atom/Runtime/Application.hpp>
#include <Atom/Runtime/ScreenManager.hpp>

#include "Content/ContentMount.hpp"
#include "InterfaceFonts.hpp"
#include "Scene/PromenadeScreen.hpp"

namespace homeless {

namespace {

constexpr float canvas_width = 560.0f;
constexpr float canvas_height = 315.0f;
constexpr float panel_right = 248.0f;
constexpr float menu_left = 30.0f;
constexpr auto start_button = atom::algo::Rect{menu_left, 109, 146, 28};
constexpr auto quit_button = atom::algo::Rect{menu_left, 145, 146, 28};
constexpr auto ivory = atom::color::Color{246, 237, 222, 255};
constexpr auto muted = atom::color::Color{201, 202, 225, 255};
constexpr auto amber = atom::color::Color{237, 180, 111, 255};
const std::string menu_music_id = "homeless-menu";

struct MenuLayout {
        float scale;
        float left;
        float top;
        float width;
        float height;
};

auto Layout(atom::algo::Vec2 output) -> MenuLayout {
    const float scale = std::min(output.GetX() / canvas_width, output.GetY() / canvas_height);
    if (scale <= 0)
        return {};
    const float width = output.GetX() / scale;
    const float height = output.GetY() / scale;
    return {scale, (canvas_width - width) * 0.5f, (canvas_height - height) * 0.5f, width, height};
}

} // namespace

MainMenuScreen::MainMenuScreen(atom::render::IRenderDevice& device, const std::filesystem::path& directory,
                               bool& render_failed)
    : device_(device), directory_(directory), render_failed_(render_failed) {}

MainMenuScreen::~MainMenuScreen() {
    music_job_.Wait();
}

auto MainMenuScreen::Create(atom::render::IRenderDevice& device, const std::filesystem::path& directory,
                            bool& render_failed) -> std::unique_ptr<MainMenuScreen> {
    auto screen = std::unique_ptr<MainMenuScreen>(new MainMenuScreen(device, directory, render_failed));
    if (!screen->renderer_.Initialize(device, directory / "Shaders"))
        return {};

    const auto image = atom::image::ImageBatchDecoder::Decode("menu://Textures/TitleWaterfront.png");
    if (!image || !image->IsValid()) {
        LOG_ERROR(atom::log::asset::Resource, "Cannot load Homeless title background");
        return {};
    }
    screen->water_ = WaterReflection::Load("menu://Textures/TitleWaterfrontMask.png");
    if (!screen->water_.Matches(image->width, image->height)) {
        LOG_ERROR(atom::log::asset::Resource, "Cannot load Homeless title water mask");
        return {};
    }
    screen->background_ = screen->renderer_.CreateTexture(image->width, image->height, image->rgba.data());
    screen->chinese_font_ = screen->renderer_.LoadFontFromMemory(ReadChineseInterfaceFont());
    screen->font_ = screen->renderer_.LoadFallbackFont();
    if (!screen->font_)
        screen->font_ = screen->chinese_font_;
    if (!screen->background_ || !screen->font_ || !screen->chinese_font_) {
        LOG_ERROR(atom::log::render::Renderer2D, "Cannot prepare Homeless title texture or font");
        return {};
    }
    return screen;
}

auto MainMenuScreen::OnActivate() -> void {
    music_job_ = atom::job::JobSystem::GetInstance().Schedule("Homeless: title music", [this] {
        if (music_.Load(menu_music_id, "menu://Audio/Serene.wav")) {
            music_.SetLooping(menu_music_id, true);
            music_.Play(menu_music_id, 38.0f);
        }
    });
}

auto MainMenuScreen::OnDeactivate() -> void {
    music_job_.Wait();
    (void)music_.Unload(menu_music_id);
}

auto MainMenuScreen::Activate(Action action) -> void {
    if (action == Action::Quit) {
        atom::runtime::Application::GetInstance().RequestStop();
    } else if (state_ == State::Ready || state_ == State::Failed) {
        state_ = State::Requested;
    }
}

auto MainMenuScreen::HandleEvent(const atom::window::IEvent& event) -> bool {
    using atom::input::Key;
    using atom::window::EventType;

    if (event.type == EventType::KeyPressed) {
        const auto& key = std::get<atom::window::KeyEvent>(event.data);
        switch (key.key) {
        case Key::Up:
        case Key::Down:
        case Key::Tab:
            selected_ = selected_ == Action::Start ? Action::Quit : Action::Start;
            return true;
        case Key::Enter:
        case Key::Space:
            Activate(selected_);
            return true;
        case Key::Escape:
            Activate(Action::Quit);
            return true;
        default:
            return false;
        }
    }

    const auto* mouse = std::get_if<atom::window::MouseEvent>(&event.data);
    if (!mouse)
        return false;
    const auto* window = atom::RenderWindow::GetInstance().GetIWindow();
    const auto size = window ? window->GetCoordinateSize() : atom::algo::Vec2{};
    const auto layout = Layout(device_.GetOutputSize());
    if (size.GetX() <= 0 || size.GetY() <= 0 || layout.scale <= 0)
        return false;
    const auto x = layout.left + mouse->x * layout.width / size.GetX();
    const auto y = layout.top + mouse->y * layout.height / size.GetY();
    if (start_button.Contains(x, y))
        selected_ = Action::Start;
    else if (quit_button.Contains(x, y))
        selected_ = Action::Quit;
    else
        return false;
    if (event.type == EventType::MouseButtonPressed && mouse->button == atom::input::MouseButton::Left)
        Activate(selected_);
    return true;
}

auto MainMenuScreen::Update(float seconds) -> void {
    water_time_ = std::fmod(water_time_ + seconds, water_cycle_seconds);
    if (state_ == State::Requested) {
        if (!MountGameContent(directory_)) {
            state_ = State::Failed;
            return;
        }
        scene_assets_.emplace();
        state_ = State::Loading;
        return;
    }
    if (state_ != State::Loading || !scene_assets_->IsReady())
        return;

    // Prepare GPU resources on the render thread, between frames.
    auto scene = PromenadeScreen::Create(device_, directory_, render_failed_, *scene_assets_);
    scene_assets_.reset();
    if (scene) {
        auto& screens = atom::ScreenManager::GetInstance();
        const auto loaded = screens.LoadScreen("Promenade", std::move(scene));
        if (loaded == atom::ScreenOpResult::Success) {
            const auto switched = screens.SwitchScreen("Promenade");
            if (switched == atom::ScreenOpResult::Success) {
                state_ = State::Ready;
                return;
            }
            (void)screens.UnloadScreen("Promenade");
            LOG_ERROR(atom::log::core::ScreenManager,
                      "Cannot activate Promenade: " + std::string{atom::ToString(switched)});
        } else {
            LOG_ERROR(atom::log::core::ScreenManager,
                      "Cannot register Promenade: " + std::string{atom::ToString(loaded)});
        }
    }

    (void)atom::fs::Vfs::GetInstance().UnmountAll("res");
    state_ = State::Failed;
}

auto MainMenuScreen::Render(atom::render::IRenderDevice& device) -> void {
    const auto layout = Layout(device.GetOutputSize());
    if (layout.scale <= 0)
        return;

    const float cover = std::max(layout.width / canvas_width, layout.height / canvas_height);
    const atom::algo::Rect backdrop{(canvas_width - canvas_width * cover) * 0.5f,
                                    (canvas_height - canvas_height * cover) * 0.5f, canvas_width * cover,
                                    canvas_height * cover};
    const atom::algo::Rect visible{layout.left, layout.top, layout.width, layout.height};
    const auto to_pixels = [&layout](const atom::algo::Rect& rect) -> atom::algo::Rect {
        return {(rect.x - layout.left) * layout.scale, (rect.y - layout.top) * layout.scale, rect.width * layout.scale,
                rect.height * layout.scale};
    };
    const auto panel = to_pixels({layout.left, layout.top, panel_right - layout.left, layout.height});

    const auto submit_backdrop = [&](const atom::render::Renderer2D::PostProcessParams& effect) {
        if (!renderer_.BeginFrame(layout.left, layout.top, layout.scale))
            return false;
        renderer_.DrawTexture(*background_, backdrop, atom::color::Color::White(), nullptr, false, false,
                              atom::render::Filter2D::Nearest);
        water_.Draw(renderer_, *background_, backdrop, visible, water_time_);
        renderer_.SetPostProcess(effect);
        return renderer_.EndFrame();
    };
    // Composite the regional blur over the sharp backdrop, then draw the menu above it.
    const float edge = layout.scale;
    const atom::render::Renderer2D::PostProcessParams blur{
        .effect = atom::render::PostProcess2DEffect::GaussianBlur,
        .has_region = true,
        .region = {-edge, -edge, panel.width + edge, panel.height + 2 * edge},
        .feather = edge,
        .amount = 2.6f * layout.scale,
    };
    if (!submit_backdrop({}) || !submit_backdrop(blur) || !renderer_.BeginFrame()) {
        FailRendering();
        return;
    }
    renderer_.SetPostProcess({});
    renderer_.DrawRect(to_pixels(visible), {15, 15, 40, 42});
    renderer_.DrawRect(panel, {12, 12, 31, 157});
    renderer_.DrawRect(to_pixels({panel_right - 0.5f, layout.top, 0.5f, layout.height}), {170, 166, 200, 105});

    // Rasterize glyphs at drawable resolution, keeping the layout in canvas units.
    const auto draw_text = [&](const atom::render::Font& font, std::string_view text, float x, float y,
                               atom::color::Color color, float size) {
        const auto position = to_pixels({x, y, 0, 0});
        renderer_.DrawText(font, text, std::round(position.x), std::round(position.y), color, size * layout.scale);
    };
    draw_text(*font_, "Homeless", menu_left, 34, ivory, 32);
    renderer_.DrawRect(to_pixels({menu_left, 79, 26, 1.5f}), amber);

    const auto draw_button = [&](Action action, const atom::algo::Rect& bounds, std::string_view label, bool enabled) {
        const bool active = enabled && selected_ == action;
        const auto fill = active ? atom::color::Color{66, 46, 53, 255} : atom::color::Color{25, 25, 48, 230};
        const auto border = active ? amber : atom::color::Color{89, 85, 116, 255};
        const auto pixels = to_pixels(bounds);
        renderer_.DrawRect(pixels, fill);
        renderer_.DrawRectOutline(pixels, border, std::max(1.0f, std::round(edge * 0.75f)));
        draw_text(*chinese_font_, label, bounds.x + 9, bounds.y + 6, enabled ? ivory : muted, 12);
    };
    const bool loading = state_ == State::Loading || state_ == State::Requested;
    draw_button(Action::Start, start_button,
                loading                   ? "加载中..."
                : state_ == State::Failed ? "重试"
                                          : "开始游戏",
                !loading);
    draw_button(Action::Quit, quit_button, "退出", true);
    if (state_ == State::Failed)
        draw_text(*font_, "Could not load the waterfront.", menu_left, 186, amber, 10);
    else if (!loading)
        draw_text(*font_, "Enter to select", menu_left, 191, muted, 9);

    if (!renderer_.EndFrame())
        FailRendering();
}

auto MainMenuScreen::FailRendering() -> void {
    render_failed_ = true;
    atom::runtime::Application::GetInstance().RequestStop();
}

} // namespace homeless
