#ifndef ATOM_HOMELESS_MAINMENUSCREEN_HPP
#define ATOM_HOMELESS_MAINMENUSCREEN_HPP

#include <filesystem>
#include <memory>
#include <optional>

#include <Atom/Core/Concurrency/Job.hpp>
#include <Atom/Presentation/Render/Renderer2D/Renderer2D.hpp>
#include <Atom/Resources/Media/Audio/Mixing/AudioMixer.hpp>
#include <Atom/Resources/Media/Audio/Playback/MusicPlayer.hpp>
#include <Atom/Runtime/Screen.hpp>

#include "Scene/PromenadeAssets.hpp"
#include "Scene/WaterReflection.hpp"

namespace homeless {

class MainMenuScreen final : public atom::Screen {
    public:
        [[nodiscard]] static auto Create(atom::render::IRenderDevice& device, const std::filesystem::path& directory,
                                         bool& render_failed) -> std::unique_ptr<MainMenuScreen>;
        ~MainMenuScreen() override;

        auto OnActivate() -> void override;
        auto OnDeactivate() -> void override;
        auto HandleEvent(const atom::window::IEvent& event) -> bool override;
        auto Update(float seconds) -> void override;
        auto Render(atom::render::IRenderDevice& device) -> void override;

    private:
        enum class Action { Start, Quit };
        enum class State { Ready, Requested, Loading, Failed };

        MainMenuScreen(atom::render::IRenderDevice& device, const std::filesystem::path& directory,
                       bool& render_failed);
        auto Activate(Action action) -> void;
        auto FailRendering() -> void;

        atom::render::IRenderDevice& device_;
        std::filesystem::path directory_;
        bool& render_failed_;
        atom::render::Renderer2D renderer_;
        atom::render::Renderer2D::Texture* background_ = nullptr;
        WaterReflection water_;
        float water_time_ = 0.0f;
        atom::render::Font* font_ = nullptr;
        atom::render::Font* chinese_font_ = nullptr;
        atom::AudioMixer mixer_;
        atom::MusicPlayer music_{mixer_};
        atom::job::JobHandle music_job_;
        std::optional<PromenadeAssets> scene_assets_;
        Action selected_ = Action::Start;
        State state_ = State::Ready;
};

} // namespace homeless

#endif // ATOM_HOMELESS_MAINMENUSCREEN_HPP
