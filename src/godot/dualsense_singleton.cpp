#include "dualsense_singleton.h"

#if defined(DUALSENSE_ENABLE_TEST_HOOKS)
#include "core/mock_backend.h"
#endif
#include "platform/null_backend.h"
#ifdef __APPLE__
#include "platform/macos_backend.h"
#else
#include "platform/hidapi_backend.h"
#endif

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>

#include <chrono>

namespace godot_dualsense {
using namespace godot;

namespace {

String to_godot(const std::string &value) {
    return String::utf8(value.c_str());
}

} // namespace

DualSense::DualSense(bool module_pinned) : module_pinned_(module_pinned) {}

bool DualSense::on_main_thread() const {
    const auto *os = OS::get_singleton();
    return os && os->get_thread_caller_id() == os->get_main_thread_id();
}

bool DualSense::valid_device_id(int64_t device_id) const {
    return on_main_thread() && core::in_range(device_id, core::kMaxDevices - 1);
}

core::DualSenseManager &DualSense::manager() {
    if (!manager_) {
        const auto *os = OS::get_singleton();
        const auto *display = DisplayServer::get_singleton();
        const bool use_null = Engine::get_singleton()->is_editor_hint() || !display ||
            os->get_environment("GODOT_DUALSENSE_BACKEND") == "null" ||
            (display->get_name().nocasecmp_to("headless") == 0 &&
             os->get_environment("GODOT_DUALSENSE_ALLOW_HEADLESS_HARDWARE") != "1");
        manager_ = std::make_unique<core::DualSenseManager>(
            use_null ? platform::create_null_backend() : platform::create_platform_backend(module_pinned_));
    }
    return *manager_;
}

void DualSense::shutdown() {
    if (manager_) {
        manager_->shutdown();
        manager_.reset();
    }
}

#if defined(DUALSENSE_ENABLE_TEST_HOOKS)
bool DualSense::use_mock_backend_for_testing() {
    if (!on_main_thread() || manager_) {
        return false;
    }
    auto backend = std::make_unique<core::MockBackend>();
    backend->connect(0);
    manager_ = std::make_unique<core::DualSenseManager>(std::move(backend));
    return true;
}
#endif

void DualSense::_bind_methods() {
    ClassDB::bind_method(D_METHOD("poll"),
                         &DualSense::poll);
    ClassDB::bind_method(D_METHOD("flush"),
                         &DualSense::flush);
    ClassDB::bind_method(D_METHOD("reset", "device_id"),
                         &DualSense::reset, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("reset_all"),
                         &DualSense::reset_all);
    ClassDB::bind_method(D_METHOD("is_device_connected", "device_id"),
                         &DualSense::is_device_connected, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_device_count"),
                         &DualSense::get_device_count);
    ClassDB::bind_method(D_METHOD("get_device_ids"),
                         &DualSense::get_device_ids);
    ClassDB::bind_method(D_METHOD("get_device_name", "device_id"),
                         &DualSense::get_device_name, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_product_id", "device_id"),
                         &DualSense::get_product_id, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_player_index", "device_id"),
                         &DualSense::get_player_index, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_transport", "device_id"),
                         &DualSense::get_transport, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_battery_level", "device_id"),
                         &DualSense::get_battery_level, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_battery_state", "device_id"),
                         &DualSense::get_battery_state, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_trigger_off", "side", "device_id"),
                         &DualSense::set_trigger_off, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_trigger_feedback", "side", "start", "strength", "device_id"),
                         &DualSense::set_trigger_feedback, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_trigger_weapon", "side", "start", "end", "strength", "device_id"),
                         &DualSense::set_trigger_weapon, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_trigger_vibration", "side", "start", "amplitude", "frequency", "device_id"),
                         &DualSense::set_trigger_vibration, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_trigger_slope", "side", "start", "end", "start_strength", "end_strength", "device_id"),
                         &DualSense::set_trigger_slope, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("play_haptic", "locality", "intensity", "sharpness", "duration", "device_id"),
                         &DualSense::play_haptic, DEFVAL(0.0), DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_rumble", "weak", "strong", "duration", "device_id"),
                         &DualSense::set_rumble, DEFVAL(0.0), DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_lightbar", "color", "device_id"),
                         &DualSense::set_lightbar, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_player_leds", "mask", "device_id"),
                         &DualSense::set_player_leds, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_player_led_count", "count", "device_id"),
                         &DualSense::set_player_led_count, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_mic_led", "mode", "device_id"),
                         &DualSense::set_mic_led, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("is_touch_active", "finger", "device_id"),
                         &DualSense::is_touch_active, DEFVAL(0), DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_touch_position", "finger", "device_id"),
                         &DualSense::get_touch_position, DEFVAL(0), DEFVAL(0));
    ClassDB::bind_method(D_METHOD("is_touchpad_pressed", "device_id"),
                         &DualSense::is_touchpad_pressed, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("is_mute_pressed", "device_id"),
                         &DualSense::is_mute_pressed, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_accelerometer", "device_id"),
                         &DualSense::get_accelerometer, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_gyroscope", "device_id"),
                         &DualSense::get_gyroscope, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("set_background_input", "enabled"),
                         &DualSense::set_background_input);
    ClassDB::bind_method(D_METHOD("set_output_route", "route", "device_id"),
                         &DualSense::set_output_route, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_diagnostics", "device_id"),
                         &DualSense::get_diagnostics, DEFVAL(0));
    ClassDB::bind_method(D_METHOD("get_backend_diagnostics"),
                         &DualSense::get_backend_diagnostics);
#if defined(DUALSENSE_ENABLE_TEST_HOOKS)
    ClassDB::bind_method(D_METHOD("use_mock_backend_for_testing"), &DualSense::use_mock_backend_for_testing);
#endif

    BIND_ENUM_CONSTANT(TRIGGER_LEFT);
    BIND_ENUM_CONSTANT(TRIGGER_RIGHT);

    BIND_ENUM_CONSTANT(LOCALITY_HANDLES);
    BIND_ENUM_CONSTANT(LOCALITY_LEFT);
    BIND_ENUM_CONSTANT(LOCALITY_RIGHT);
    BIND_ENUM_CONSTANT(LOCALITY_LEFT_TRIGGER);
    BIND_ENUM_CONSTANT(LOCALITY_RIGHT_TRIGGER);

    BIND_ENUM_CONSTANT(MIC_LED_OFF);
    BIND_ENUM_CONSTANT(MIC_LED_ON);
    BIND_ENUM_CONSTANT(MIC_LED_PULSE);

    BIND_ENUM_CONSTANT(TRANSPORT_NONE);
    BIND_ENUM_CONSTANT(TRANSPORT_USB);
    BIND_ENUM_CONSTANT(TRANSPORT_BLUETOOTH);
    BIND_ENUM_CONSTANT(TRANSPORT_UNKNOWN);

    BIND_ENUM_CONSTANT(BATTERY_UNKNOWN);
    BIND_ENUM_CONSTANT(BATTERY_DISCHARGING);
    BIND_ENUM_CONSTANT(BATTERY_CHARGING);
    BIND_ENUM_CONSTANT(BATTERY_FULL);

    BIND_ENUM_CONSTANT(ROUTE_AUTO);
    BIND_ENUM_CONSTANT(ROUTE_RAW_HID);
    BIND_ENUM_CONSTANT(ROUTE_BOTH);

    ADD_SIGNAL(MethodInfo("device_connected", PropertyInfo(Variant::INT, "device_id")));
    ADD_SIGNAL(MethodInfo("device_disconnected", PropertyInfo(Variant::INT, "device_id")));
}

void DualSense::poll() {
    if (!on_main_thread()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto events = manager().poll(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
    for (const auto &event : events) {
        emit_signal(event.connected ? "device_connected" : "device_disconnected", event.device_id);
    }
}

void DualSense::flush() {
    if (on_main_thread() && manager_) {
        manager_->flush();
    }
}

void DualSense::reset(int64_t device_id) {
    if (valid_device_id(device_id) && manager_) {
        manager_->reset(device_id);
    }
}

void DualSense::reset_all() {
    if (on_main_thread() && manager_) {
        manager_->reset_all();
    }
}

bool DualSense::is_device_connected(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    return manager().is_device_connected(device_id);
}

int DualSense::get_device_count() {
    if (!on_main_thread()) {
        return {};
    }
    return manager().get_device_count();
}

PackedInt32Array DualSense::get_device_ids() {
    if (!on_main_thread()) {
        return {};
    }
    PackedInt32Array result;
    for (const int id : manager().get_device_ids()) {
        result.append(id);
    }
    return result;
}

String DualSense::get_device_name(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    return to_godot(manager().get_device_name(device_id));
}

int DualSense::get_product_id(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    return manager().get_product_id(device_id);
}

int DualSense::get_player_index(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return -1;
    }
    return manager().get_player_index(device_id);
}

int DualSense::get_transport(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return TRANSPORT_NONE;
    }
    return static_cast<int>(manager().get_transport(device_id));
}

double DualSense::get_battery_level(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return -1.0;
    }
    return manager().get_battery_level(device_id);
}

int DualSense::get_battery_state(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return BATTERY_UNKNOWN;
    }
    return static_cast<int>(manager().get_battery_state(device_id));
}

void DualSense::set_trigger_off(int64_t side, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(side, TRIGGER_RIGHT)) {
        return;
    }
    manager().set_trigger_off(side, device_id);
}

void DualSense::set_trigger_feedback(int64_t side, double start, double strength, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(side, TRIGGER_RIGHT)) {
        return;
    }
    manager().set_trigger_feedback(side, core::sanitize_unit(start), core::sanitize_unit(strength), device_id);
}

void DualSense::set_trigger_weapon(int64_t side, double start, double end, double strength, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(side, TRIGGER_RIGHT)) {
        return;
    }
    manager().set_trigger_weapon(side, core::sanitize_unit(start), core::sanitize_unit(end), core::sanitize_unit(strength), device_id);
}

void DualSense::set_trigger_vibration(int64_t side, double start, double amplitude, double frequency, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(side, TRIGGER_RIGHT)) {
        return;
    }
    manager().set_trigger_vibration(side, core::sanitize_unit(start), core::sanitize_unit(amplitude), core::sanitize_unit(frequency), device_id);
}

void DualSense::set_trigger_slope(int64_t side, double start, double end, double start_strength, double end_strength, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(side, TRIGGER_RIGHT)) {
        return;
    }
    manager().set_trigger_slope(side, core::sanitize_unit(start), core::sanitize_unit(end), core::sanitize_unit(start_strength), core::sanitize_unit(end_strength), device_id);
}

void DualSense::play_haptic(int64_t locality, double intensity, double sharpness, double duration, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(locality, LOCALITY_RIGHT_TRIGGER)) {
        return;
    }
    manager().play_haptic(locality, core::sanitize_unit(intensity), core::sanitize_unit(sharpness), duration, device_id);
}

void DualSense::set_rumble(double weak, double strong, double duration, int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return;
    }
    manager().set_rumble(core::sanitize_unit(weak), core::sanitize_unit(strong), duration, device_id);
}

void DualSense::set_lightbar(const Color &color, int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return;
    }
    manager().set_lightbar({core::sanitize_unit(color.r), core::sanitize_unit(color.g), core::sanitize_unit(color.b)}, device_id);
}

void DualSense::set_player_leds(int64_t mask, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(mask, 31)) {
        return;
    }
    manager().set_player_leds(mask, device_id);
}

void DualSense::set_player_led_count(int64_t count, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(count, 5)) {
        return;
    }
    manager().set_player_led_count(count, device_id);
}

void DualSense::set_mic_led(int64_t mode, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(mode, MIC_LED_PULSE)) {
        return;
    }
    manager().set_mic_led(mode, device_id);
}

bool DualSense::is_touch_active(int64_t finger, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(finger, 1)) {
        return {};
    }
    return manager().is_touch_active(finger, device_id);
}

Vector2 DualSense::get_touch_position(int64_t finger, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(finger, 1)) {
        return {};
    }
    const auto value = manager().get_touch_position(finger, device_id);
    return {static_cast<real_t>(value.x), static_cast<real_t>(value.y)};
}

bool DualSense::is_touchpad_pressed(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    return manager().is_touchpad_pressed(device_id);
}

bool DualSense::is_mute_pressed(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    return manager().is_mute_pressed(device_id);
}

Vector3 DualSense::get_accelerometer(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    const auto value = manager().get_accelerometer(device_id);
    return {static_cast<real_t>(value.x), static_cast<real_t>(value.y), static_cast<real_t>(value.z)};
}

Vector3 DualSense::get_gyroscope(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    const auto value = manager().get_gyroscope(device_id);
    return {static_cast<real_t>(value.x), static_cast<real_t>(value.y), static_cast<real_t>(value.z)};
}

void DualSense::set_background_input(bool enabled) {
    if (!on_main_thread()) {
        return;
    }
    manager().set_background_input(enabled);
}

void DualSense::set_output_route(int64_t route, int64_t device_id) {
    if (!valid_device_id(device_id) || !core::in_range(route, ROUTE_BOTH)) {
        return;
    }
    manager().set_output_route(route, device_id);
}

Dictionary DualSense::get_diagnostics(int64_t device_id) {
    if (!valid_device_id(device_id)) {
        return {};
    }
    const auto d = manager().get_diagnostics(device_id);
    Dictionary result;
    result["backend"] = to_godot(d.backend);
    result["transport"] = static_cast<int>(d.transport);
    result["pairing_status"] = to_godot(d.pairing_status);
    result["hid_status"] = to_godot(d.hid_status);
    result["raw_sends"] = static_cast<int64_t>(d.raw_sends);
    result["haptics_played"] = static_cast<int64_t>(d.haptics_played);
    result["last_haptic_error"] = to_godot(d.last_haptic_error);
    result["route"] = static_cast<int>(d.route);
    return result;
}

Dictionary DualSense::get_backend_diagnostics() {
    if (!on_main_thread()) {
        return {};
    }
    const auto d = manager().get_backend_diagnostics();
    Dictionary result;
    result["backend"] = to_godot(d.backend);
    result["initialized"] = d.initialized;
    result["device_count"] = d.device_count;
    result["permission_warning"] = to_godot(d.permission_warning);
    result["error"] = to_godot(d.error);
    return result;
}

} // namespace godot_dualsense
