#pragma once

#include "backend.h"

#include <memory>

namespace godot_dualsense::core {

struct DeviceEvent {
    int device_id;
    bool connected;
};

class DualSenseManager {
public:
    explicit DualSenseManager(std::unique_ptr<DualSenseBackend> backend);
    ~DualSenseManager();

    std::vector<DeviceEvent> poll(int64_t now_ms);
    void flush();
    void reset(int64_t device_id = 0);
    void reset_all();
    void shutdown();

    bool is_device_connected(int64_t device_id = 0);
    int get_device_count();
    std::vector<int> get_device_ids();
    std::string get_device_name(int64_t device_id = 0);
    uint16_t get_product_id(int64_t device_id = 0);
    int get_player_index(int64_t device_id = 0);
    Transport get_transport(int64_t device_id = 0);
    double get_battery_level(int64_t device_id = 0);
    BatteryState get_battery_state(int64_t device_id = 0);

    void set_trigger_off(int64_t side, int64_t device_id = 0);
    void set_trigger_feedback(int64_t side, double start, double strength, int64_t device_id = 0);
    void set_trigger_weapon(int64_t side, double start, double end, double strength, int64_t device_id = 0);
    void set_trigger_vibration(int64_t side, double start, double amplitude, double frequency, int64_t device_id = 0);
    void set_trigger_slope(int64_t side, double start, double end, double start_strength, double end_strength,
                           int64_t device_id = 0);
    void play_haptic(int64_t locality, double intensity, double sharpness, double duration = 0, int64_t device_id = 0);
    void set_rumble(double weak, double strong, double duration = 0, int64_t device_id = 0);
    void set_lightbar(Rgb color, int64_t device_id = 0);
    void set_player_leds(int64_t mask, int64_t device_id = 0);
    void set_player_led_count(int64_t count, int64_t device_id = 0);
    void set_mic_led(int64_t mode, int64_t device_id = 0);

    bool is_touch_active(int64_t finger = 0, int64_t device_id = 0);
    Vec2 get_touch_position(int64_t finger = 0, int64_t device_id = 0);
    bool is_touchpad_pressed(int64_t device_id = 0);
    bool is_mute_pressed(int64_t device_id = 0);
    Vec3 get_accelerometer(int64_t device_id = 0);
    Vec3 get_gyroscope(int64_t device_id = 0);

    void set_background_input(bool enabled);
    void set_output_route(int64_t route, int64_t device_id = 0);
    DeviceDiagnostics get_diagnostics(int64_t device_id = 0);
    BackendDiagnostics get_backend_diagnostics();

private:
    struct TimedRumble {
        RumbleState motors;
        std::optional<int64_t> expires_at;
    };

    struct Device {
        BackendDeviceSnapshot snapshot;
        OutputState desired;
        uint32_t active = 0;
        uint32_t dirty = 0;
        OutputRoute route = OutputRoute::Auto;
        TimedRumble base_rumble;
        TimedRumble haptic_overlay;
        int64_t last_rumble_send = 0;

        template <typename Value>
        void set(Value &field, const Value &value, uint32_t bit) {
            if (!(active & bit) || !(field == value)) {
                field = value;
                active |= bit;
                dirty |= bit;
            }
        }
    };

    bool ensure_initialized();
    Device *find_device(int64_t device_id);
    InputState get_input(int64_t device_id);
    void set_trigger(int64_t side, const TriggerEffect &effect, int64_t device_id);
    void update_timers(Device &device);
    void update_rumble(Device &device);
    void flush_device(Device &device, bool immediate);
    void reset_device(Device &device);

    std::unique_ptr<DualSenseBackend> backend_;
    std::array<std::optional<Device>, kMaxDevices> devices_;
    bool initialized_ = false;
    int64_t now_ms_ = 0;
};

} // namespace godot_dualsense::core
