#pragma once

#include "types.h"

#include <vector>

namespace godot_dualsense::core {

struct BackendDeviceSnapshot {
    int backend_slot = -1;
    uint64_t generation = 0;
    uint16_t product_id = kProductIdDualSense;
    int player_index = -1;
    Transport transport = Transport::Unknown;
    InputState input;
    bool needs_full_sync = false;
};

// Backend entry points are called from the main thread. Workers own I/O state.
class DualSenseBackend {
public:
    virtual ~DualSenseBackend() = default;
    virtual void initialize() = 0;
    virtual void shutdown() = 0;

    // Return all currently connected devices. Use a new generation if a slot is
    // replaced between polls, and report needs_full_sync as a one-shot flag.
    virtual void poll_backend(int64_t now_ms, std::vector<BackendDeviceSnapshot> &devices_out) = 0;
    virtual void apply_output(int backend_slot, const OutputState &state, uint32_t dirty_mask,
                              OutputRoute route, bool immediate) = 0;
    virtual bool uses_hid_rumble(int backend_slot, OutputRoute route) const = 0;
    virtual bool play_native_haptic(int backend_slot, HapticLocality locality, double intensity,
                                    double sharpness, double duration) = 0;
    virtual void stop_haptics(int) {}
    virtual void on_route_changing(int backend_slot, OutputRoute old_route, OutputRoute new_route) = 0;
    virtual void set_background_input(bool enabled) = 0;
    virtual DeviceDiagnostics get_device_diagnostics(int backend_slot) const = 0;
    virtual BackendDiagnostics get_backend_diagnostics() const = 0;
};

} // namespace godot_dualsense::core
