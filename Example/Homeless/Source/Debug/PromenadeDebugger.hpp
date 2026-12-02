#ifndef ATOM_HOMELESS_PROMENADEDEBUGGER_HPP
#define ATOM_HOMELESS_PROMENADEDEBUGGER_HPP

#include <Atom/Debugger/DebuggerConfig.hpp>

#if ATOM_ENABLE_DEBUGGER
#include <Atom/Debugger/Panels/FpsDebugger.hpp>
#include <Atom/Debugger/Panels/JobDebugger.hpp>
#include <Atom/Debugger/Panels/LogDebugger.hpp>
#include <Atom/Debugger/Panels/RenderDebugger.hpp>
#include <Atom/Debugger/Panels/ThreadDebugger.hpp>
#include <Atom/Runtime/Application.hpp>
#else
namespace atom::runtime {
class Application;
}
#endif

namespace homeless {

class PromenadeDebugger final {
    public:
        auto Attach(atom::runtime::Application& application) -> void;

#if ATOM_ENABLE_DEBUGGER
    private:
        auto SetVisible(bool visible) -> void;

        bool visible_ = false;
        atom::debugger::FpsDebugger fps_;
        atom::debugger::JobDebugger jobs_;
        atom::debugger::RenderDebugger render_;
        atom::debugger::ThreadDebugger threads_;
        atom::debugger::LogDebugger logs_;
        atom::runtime::RuntimeConnection event_;
        atom::runtime::RuntimeConnection shutdown_;
#endif
};

} // namespace homeless

#endif // ATOM_HOMELESS_PROMENADEDEBUGGER_HPP
