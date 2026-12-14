#include "register_types.h"

#include "dualsense_singleton.h"
#include "platform/module_pin.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/godot.hpp>

namespace godot_dualsense {
using namespace godot;

namespace {

DualSense *singleton = nullptr;

} // namespace

void initialize_module(ModuleInitializationLevel level) {
    if (level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    GDREGISTER_ABSTRACT_CLASS(DualSense);
    const bool module_pinned = platform::pin_current_module();
    singleton = memnew(DualSense(module_pinned));
    Engine::get_singleton()->register_singleton("DualSense", singleton);
}

void uninitialize_module(ModuleInitializationLevel level) {
    if (level != MODULE_INITIALIZATION_LEVEL_SCENE || !singleton) {
        return;
    }
    singleton->shutdown();
    Engine::get_singleton()->unregister_singleton("DualSense");
    memdelete(singleton);
    singleton = nullptr;
}

} // namespace godot_dualsense

extern "C" GDExtensionBool GDE_EXPORT godot_dualsense_library_init(
        GDExtensionInterfaceGetProcAddress get_proc_address, GDExtensionClassLibraryPtr library,
        GDExtensionInitialization *initialization) {
    godot::GDExtensionBinding::InitObject init(get_proc_address, library, initialization);
    init.register_initializer(godot_dualsense::initialize_module);
    init.register_terminator(godot_dualsense::uninitialize_module);
    init.set_minimum_library_initialization_level(godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init.init();
}
