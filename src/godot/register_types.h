#pragma once

#include <godot_cpp/core/class_db.hpp>

namespace godot_dualsense {

void initialize_module(godot::ModuleInitializationLevel level);
void uninitialize_module(godot::ModuleInitializationLevel level);

} // namespace godot_dualsense
