#include "PromenadeDebugger.hpp"

#if ATOM_ENABLE_DEBUGGER
#include <variant>

#include <Atom/Backend/Contracts/Window/IWindow.hpp>
#include <Atom/Core/Concurrency/JobSystem.hpp>
#endif

namespace homeless {

auto PromenadeDebugger::Attach([[maybe_unused]] atom::runtime::Application& application) -> void {
#if ATOM_ENABLE_DEBUGGER
    auto& window = application.GetWindow();
    SetVisible(false);

    // The first panel registers the overlay's own shutdown observer.
    shutdown_ = application.AddShutdownObserver([this] {
        logs_.Detach();
        threads_.Detach();
        render_.Detach();
        jobs_.Detach();
        fps_.Detach();
    });

    fps_.Attach(window);
    if (atom::job::JobSystem::GetInstance().IsRunning()) {
        jobs_.Attach(window);
    }
    render_.Attach(window);
    threads_.Attach(window);
    logs_.Attach(window);

    event_ = application.AddEventObserver([this](const atom::window::IEvent& event) {
        const auto* key = std::get_if<atom::window::KeyEvent>(&event.data);
        if (event.type == atom::window::EventType::KeyPressed && key && !key->is_repeat &&
            key->key == atom::input::Key::F3) {
            SetVisible(!visible_);
        }
    });
#endif
}

#if ATOM_ENABLE_DEBUGGER
auto PromenadeDebugger::SetVisible(bool visible) -> void {
    visible_ = visible;
    fps_.SetEnabled(visible);
    jobs_.SetEnabled(visible);
    render_.SetEnabled(visible);
    threads_.SetEnabled(visible);
    logs_.SetEnabled(visible);
}
#endif

} // namespace homeless
