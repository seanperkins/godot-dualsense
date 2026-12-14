#pragma once

#include "core/backend.h"

#include <memory>

namespace godot_dualsense::platform {

std::unique_ptr<core::DualSenseBackend> create_platform_backend(bool module_pinned);

} // namespace godot_dualsense::platform
