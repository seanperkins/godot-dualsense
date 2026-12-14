#pragma once

#include "core/manager.h"

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/core/binder_common.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>

namespace godot_dualsense {

class DualSense final : public godot::Object {
    GDCLASS(DualSense, godot::Object)

public:
    enum TriggerSide {
        TRIGGER_LEFT = 0,
        TRIGGER_RIGHT = 1,
    };

    enum HapticLocality {
        LOCALITY_HANDLES = 0,
        LOCALITY_LEFT = 1,
        LOCALITY_RIGHT = 2,
        LOCALITY_LEFT_TRIGGER = 3,
        LOCALITY_RIGHT_TRIGGER = 4,
    };

    enum MicLedMode {
        MIC_LED_OFF = 0,
        MIC_LED_ON = 1,
        MIC_LED_PULSE = 2,
    };

    enum Transport {
        TRANSPORT_NONE = 0,
        TRANSPORT_USB = 1,
        TRANSPORT_BLUETOOTH = 2,
        TRANSPORT_UNKNOWN = 3,
    };

    enum BatteryState {
        BATTERY_UNKNOWN = 0,
        BATTERY_DISCHARGING = 1,
        BATTERY_CHARGING = 2,
        BATTERY_FULL = 3,
    };

    enum OutputRoute {
        ROUTE_AUTO = 0,
        ROUTE_RAW_HID = 1,
        ROUTE_BOTH = 2,
    };

    explicit DualSense(bool module_pinned = false);
    void shutdown();
#if defined(DUALSENSE_ENABLE_TEST_HOOKS)
    bool use_mock_backend_for_testing();
#endif

    void poll();
    void flush();
    void reset(int64_t device_id = 0);
    void reset_all();
    bool is_device_connected(int64_t device_id = 0);
    int get_device_count();
    godot::PackedInt32Array get_device_ids();
    godot::String get_device_name(int64_t device_id = 0);
    int get_product_id(int64_t device_id = 0);
    int get_player_index(int64_t device_id = 0);
    int get_transport(int64_t device_id = 0);
    double get_battery_level(int64_t device_id = 0);
    int get_battery_state(int64_t device_id = 0);
    void set_trigger_off(int64_t side, int64_t device_id = 0);
    void set_trigger_feedback(int64_t side, double start, double strength, int64_t device_id = 0);
    void set_trigger_weapon(int64_t side, double start, double end, double strength, int64_t device_id = 0);
    void set_trigger_vibration(int64_t side, double start, double amplitude, double frequency, int64_t device_id = 0);
    void set_trigger_slope(int64_t side, double start, double end, double start_strength, double end_strength, int64_t device_id = 0);
    void play_haptic(int64_t locality, double intensity, double sharpness, double duration = 0.0, int64_t device_id = 0);
    void set_rumble(double weak, double strong, double duration = 0.0, int64_t device_id = 0);
    void set_lightbar(const godot::Color &color, int64_t device_id = 0);
    void set_player_leds(int64_t mask, int64_t device_id = 0);
    void set_player_led_count(int64_t count, int64_t device_id = 0);
    void set_mic_led(int64_t mode, int64_t device_id = 0);
    bool is_touch_active(int64_t finger = 0, int64_t device_id = 0);
    godot::Vector2 get_touch_position(int64_t finger = 0, int64_t device_id = 0);
    bool is_touchpad_pressed(int64_t device_id = 0);
    bool is_mute_pressed(int64_t device_id = 0);
    godot::Vector3 get_accelerometer(int64_t device_id = 0);
    godot::Vector3 get_gyroscope(int64_t device_id = 0);
    void set_background_input(bool enabled);
    void set_output_route(int64_t route, int64_t device_id = 0);
    godot::Dictionary get_diagnostics(int64_t device_id = 0);
    godot::Dictionary get_backend_diagnostics();

protected:
    static void _bind_methods();

private:
    core::DualSenseManager &manager();
    bool on_main_thread() const;
    bool valid_device_id(int64_t device_id) const;

    const bool module_pinned_;
    std::unique_ptr<core::DualSenseManager> manager_;
};

} // namespace godot_dualsense

VARIANT_ENUM_CAST(godot_dualsense::DualSense::TriggerSide);
VARIANT_ENUM_CAST(godot_dualsense::DualSense::HapticLocality);
VARIANT_ENUM_CAST(godot_dualsense::DualSense::MicLedMode);
VARIANT_ENUM_CAST(godot_dualsense::DualSense::Transport);
VARIANT_ENUM_CAST(godot_dualsense::DualSense::BatteryState);
VARIANT_ENUM_CAST(godot_dualsense::DualSense::OutputRoute);
