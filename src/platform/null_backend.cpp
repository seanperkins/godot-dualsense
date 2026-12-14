#include "null_backend.h"

namespace godot_dualsense::platform {
using namespace core;

namespace {

class NullBackend final : public DualSenseBackend {
public:
    void initialize() override { initialized_ = true; }
    void shutdown() override { initialized_ = false; }
    void poll_backend(int64_t, std::vector<BackendDeviceSnapshot> &devices_out) override { devices_out.clear(); }
    void apply_output(int, const OutputState &, uint32_t, OutputRoute, bool) override {}
    bool uses_hid_rumble(int, OutputRoute) const override { return false; }
    bool play_native_haptic(int, HapticLocality, double, double, double) override { return false; }
    void on_route_changing(int, OutputRoute, OutputRoute) override {}
    void set_background_input(bool) override {}
    DeviceDiagnostics get_device_diagnostics(int) const override { return {}; }

    BackendDiagnostics get_backend_diagnostics() const override {
        return {"null", initialized_, 0, {}, {}};
    }

private:
    bool initialized_ = false;
};

} // namespace

std::unique_ptr<DualSenseBackend> create_null_backend() {
    return std::make_unique<NullBackend>();
}

} // namespace godot_dualsense::platform
