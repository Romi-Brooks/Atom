/**
 * @file Homeless.cpp
 * @brief Mounts the title content, presents the main menu, and runs the application.
 */

#include "Content/ContentMount.hpp"
#include "Debug/PromenadeDebugger.hpp"
#include "UI/MainMenuScreen.hpp"

#include <string>
#include <utility>

#include <Atom/AtomMain.hpp>
#include <Atom/Core/Concurrency/JobSystem.hpp>
#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Platform/ApplicationPaths.hpp>
#include <Atom/Platform/Window/RenderWindow.hpp>
#include <Atom/Runtime/Application.hpp>
#include <Atom/Runtime/ScreenManager.hpp>

namespace {

struct JobSession final {
        atom::job::JobSystem& scheduler;
        ~JobSession() {
            scheduler.Shutdown();
        }
};

} // namespace

auto atom::platform::ApplicationMain(int, char**) -> int {
    atom::Log::SetConsoleOutputUtf8();
    atom::Log::SetViewLogLevel(atom::LogLevel::ATOM_INFO);

    const auto directory = atom::platform::ApplicationBasePath();
    if (!directory) {
        LOG_ERROR(atom::log::core::Main, directory.error().Message());
        return 1;
    }
    if (!homeless::MountMenuContent(*directory)) {
        return 1;
    }

    auto& application = atom::runtime::Application::GetInstance();
    atom::runtime::ApplicationConfig display_config{};
    display_config.title = "Homeless";
    display_config.resolution = atom::algo::Vec2{1920.0f, 1080.0f};
    display_config.render_backend = atom::backend::RenderBackendId::SdlGpu;
    display_config.present_mode = atom::render::PresentMode::VSync;
    display_config.gpu_driver = atom::backend::GpuDriver::Vulkan;
    display_config.window_mode = atom::window::WindowMode::Windowed;
    display_config.frames_in_flight = 3;
    display_config.fps = 60;

    const auto initialized = application.Initialize(display_config);
    if (!initialized) {
        LOG_ERROR(atom::log::core::Main, "Window initialization failed: " + initialized.error().Message());
        return 1;
    }

    auto* device = application.GetWindow().GetRenderDevice();
    if (!device) {
        application.Shutdown();
        return 1;
    }

    auto& scheduler = atom::job::JobSystem::GetInstance();
    // Keep workers available while Application::Shutdown tears down the screens.
    const JobSession jobs{scheduler};
    const bool jobs_started = scheduler.Start();
    if (!jobs_started) {
        LOG_WARNING(atom::log::concurrency::JobSystem,
                    "Homeless is loading required graphics synchronously. Background audio is unavailable.");
    }

    bool render_failed = false;
    auto screen = homeless::MainMenuScreen::Create(*device, *directory, render_failed);
    if (!screen) {
        application.Shutdown();
        return 1;
    }
    auto& screens = application.GetScreenManager();
    const auto loaded = screens.LoadScreen("MainMenu", std::move(screen));
    if (loaded != atom::ScreenOpResult::Success) {
        LOG_ERROR(atom::log::core::ScreenManager, "Cannot register MainMenu: " + std::string{atom::ToString(loaded)});
        application.Shutdown();
        return 1;
    }
    const auto switched = screens.SwitchScreen("MainMenu");
    if (switched != atom::ScreenOpResult::Success) {
        LOG_ERROR(atom::log::core::ScreenManager, "Cannot activate MainMenu: " + std::string{atom::ToString(switched)});
        application.Shutdown();
        return 1;
    }

    homeless::PromenadeDebugger debugger{};
    debugger.Attach(application);

    application.Run();
    if (jobs_started) {
        const auto stats = scheduler.Stats();
        LOG_INFO(atom::log::concurrency::JobSystem,
                 "Homeless jobs submitted/completed: " + std::to_string(stats.submitted) + '/' +
                     std::to_string(stats.completed));
    }
    return render_failed ? 1 : 0;
}
