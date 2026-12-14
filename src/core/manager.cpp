#include "manager.h"

#include "hid_protocol.h"

#include <limits>
#include <utility>

namespace godot_dualsense::core {
namespace {

int64_t deadline_after(int64_t now_ms, int64_t delay_ms) {
    return std::min(now_ms, std::numeric_limits<int64_t>::max() - delay_ms) + delay_ms;
}

int64_t milliseconds(double seconds) {
    return static_cast<int64_t>(std::round(seconds * 1000.0));
}

RumbleState haptic_motors(HapticLocality locality, double intensity, double sharpness) {
    switch (locality) {
        case HapticLocality::Left:
        case HapticLocality::LeftTrigger:
            return {intensity * sharpness * 0.4, intensity};
        case HapticLocality::Right:
        case HapticLocality::RightTrigger:
            return {intensity, intensity * (1.0 - sharpness) * 0.4};
        case HapticLocality::Handles:
            return {intensity * (0.5 + 0.5 * sharpness), intensity * (1.0 - 0.5 * sharpness)};
    }
    return {};
}

} // namespace

DualSenseManager::DualSenseManager(std::unique_ptr<DualSenseBackend> backend)
    : backend_(std::move(backend)) {}

DualSenseManager::~DualSenseManager() {
    shutdown();
}

bool DualSenseManager::ensure_initialized() {
    if (!backend_) {
        return false;
    }
    if (!initialized_) {
        backend_->initialize();
        initialized_ = true;
    }
    return true;
}

DualSenseManager::Device *DualSenseManager::find_device(int64_t device_id) {
    if (!in_range(device_id, kMaxDevices - 1) || !ensure_initialized()) {
        return nullptr;
    }
    auto &slot = devices_[static_cast<std::size_t>(device_id)];
    return slot ? &*slot : nullptr;
}

std::vector<DeviceEvent> DualSenseManager::poll(int64_t now_ms) {
    if (!ensure_initialized()) {
        return {};
    }
    now_ms_ = std::max(now_ms_, now_ms);
    std::vector<BackendDeviceSnapshot> snapshots;
    backend_->poll_backend(now_ms_, snapshots);
    std::vector<DeviceEvent> events;

    for (int id = 0; id < kMaxDevices; ++id) {
        auto &device = devices_[id];
        if (!device) {
            continue;
        }
        const auto found = std::find_if(snapshots.begin(), snapshots.end(), [&](const auto &snapshot) {
            return snapshot.backend_slot == device->snapshot.backend_slot &&
                   snapshot.generation == device->snapshot.generation;
        });
        if (found == snapshots.end()) {
            device.reset();
            events.push_back({id, false});
        }
    }

    for (const auto &snapshot : snapshots) {
        if (snapshot.backend_slot < 0) {
            continue;
        }
        auto device = std::find_if(devices_.begin(), devices_.end(), [&](const auto &item) {
            return item && item->snapshot.backend_slot == snapshot.backend_slot;
        });
        if (device == devices_.end()) {
            device = std::find(devices_.begin(), devices_.end(), std::nullopt);
            if (device == devices_.end()) {
                continue;
            }
            device->emplace();
            events.push_back({static_cast<int>(device - devices_.begin()), true});
        }
        (*device)->snapshot = snapshot;
        if (snapshot.needs_full_sync) {
            (*device)->dirty |= (*device)->active;
        }
    }

    for (auto &device : devices_) {
        if (device) {
            update_timers(*device);
            flush_device(*device, false);
        }
    }
    return events;
}

void DualSenseManager::update_timers(Device &device) {
    for (auto *layer : {&device.base_rumble, &device.haptic_overlay}) {
        if (layer->expires_at && now_ms_ >= *layer->expires_at) {
            *layer = {};
            update_rumble(device);
        }
    }
    if (!(device.desired.rumble == RumbleState{}) &&
        now_ms_ - device.last_rumble_send >= 2000 &&
        backend_->uses_hid_rumble(device.snapshot.backend_slot, device.route)) {
        device.dirty |= DIRTY_RUMBLE;
    }
}

void DualSenseManager::update_rumble(Device &device) {
    const auto &base = device.base_rumble.motors;
    const auto &overlay = device.haptic_overlay.motors;
    device.set(device.desired.rumble, {std::max(base.weak, overlay.weak), std::max(base.strong, overlay.strong)},
               DIRTY_RUMBLE);
}

void DualSenseManager::flush_device(Device &device, bool immediate) {
    if (device.dirty == 0) {
        return;
    }
    backend_->apply_output(device.snapshot.backend_slot, device.desired, device.dirty, device.route, immediate);
    if (device.dirty & DIRTY_RUMBLE) {
        device.last_rumble_send = now_ms_;
    }
    device.dirty = 0;
}

void DualSenseManager::flush() {
    if (initialized_) {
        for (auto &device : devices_) {
            if (device) {
                flush_device(*device, true);
            }
        }
    }
}

void DualSenseManager::reset_device(Device &device) {
    backend_->stop_haptics(device.snapshot.backend_slot);
    device.desired = {};
    device.base_rumble = {};
    device.haptic_overlay = {};
    device.active = DIRTY_ALL;
    device.dirty = DIRTY_ALL;
    flush_device(device, true);
}

void DualSenseManager::reset(int64_t device_id) {
    if (initialized_) {
        if (auto *device = find_device(device_id)) {
            reset_device(*device);
        }
    }
}

void DualSenseManager::reset_all() {
    if (initialized_) {
        for (auto &device : devices_) {
            if (device) {
                reset_device(*device);
            }
        }
    }
}

void DualSenseManager::shutdown() {
    if (!initialized_) {
        return;
    }
    reset_all();
    backend_->shutdown();
    backend_.reset();
    devices_ = {};
    initialized_ = false;
}

bool DualSenseManager::is_device_connected(int64_t device_id) {
    return find_device(device_id) != nullptr;
}

int DualSenseManager::get_device_count() {
    if (!ensure_initialized()) {
        return 0;
    }
    return static_cast<int>(std::count_if(devices_.begin(), devices_.end(), [](const auto &device) {
        return device.has_value();
    }));
}

std::vector<int> DualSenseManager::get_device_ids() {
    std::vector<int> ids;
    if (ensure_initialized()) {
        for (int id = 0; id < kMaxDevices; ++id) {
            if (devices_[id]) {
                ids.push_back(id);
            }
        }
    }
    return ids;
}

std::string DualSenseManager::get_device_name(int64_t device_id) {
    if (const auto *device = find_device(device_id)) {
        return device->snapshot.product_id == kProductIdDualSenseEdge ? "DualSense Edge" : "DualSense";
    }
    return {};
}

uint16_t DualSenseManager::get_product_id(int64_t device_id) {
    const auto *device = find_device(device_id);
    return device ? device->snapshot.product_id : 0;
}

int DualSenseManager::get_player_index(int64_t device_id) {
    const auto *device = find_device(device_id);
    return device && in_range(device->snapshot.player_index, 3) ? device->snapshot.player_index : -1;
}

Transport DualSenseManager::get_transport(int64_t device_id) {
    const auto *device = find_device(device_id);
    return device ? device->snapshot.transport : Transport::None;
}

InputState DualSenseManager::get_input(int64_t device_id) {
    const auto *device = find_device(device_id);
    return device ? device->snapshot.input : InputState{};
}

double DualSenseManager::get_battery_level(int64_t device_id) {
    return get_input(device_id).battery_level;
}

BatteryState DualSenseManager::get_battery_state(int64_t device_id) {
    return get_input(device_id).battery_state;
}

void DualSenseManager::set_trigger(int64_t side, const TriggerEffect &effect, int64_t device_id) {
    const auto valid_side = validate_side(side);
    if (!valid_side) {
        return;
    }
    if (auto *device = find_device(device_id)) {
        if (*valid_side == TriggerSide::Left) {
            device->set(device->desired.left_trigger, effect, DIRTY_LEFT_TRIGGER);
        } else {
            device->set(device->desired.right_trigger, effect, DIRTY_RIGHT_TRIGGER);
        }
    }
}

void DualSenseManager::set_trigger_off(int64_t side, int64_t device_id) {
    set_trigger(side, {}, device_id);
}

void DualSenseManager::set_trigger_feedback(int64_t side, double start, double strength, int64_t device_id) {
    set_trigger(side, {TriggerMode::Feedback, sanitize_unit(start), 0, sanitize_unit(strength)}, device_id);
}

void DualSenseManager::set_trigger_weapon(int64_t side, double start, double end, double strength,
                                          int64_t device_id) {
    const auto range = normalize_range(start, end);
    set_trigger(side, {TriggerMode::Weapon, range.start, range.end, sanitize_unit(strength)}, device_id);
}

void DualSenseManager::set_trigger_vibration(int64_t side, double start, double amplitude, double frequency,
                                             int64_t device_id) {
    set_trigger(side, {TriggerMode::Vibration, sanitize_unit(start), 0, sanitize_unit(amplitude),
                       0, sanitize_unit(frequency)}, device_id);
}

void DualSenseManager::set_trigger_slope(int64_t side, double start, double end, double start_strength,
                                         double end_strength, int64_t device_id) {
    const auto range = normalize_range(start, end);
    set_trigger(side, {TriggerMode::Slope, range.start, range.end, sanitize_unit(start_strength),
                       sanitize_unit(end_strength)}, device_id);
}

void DualSenseManager::play_haptic(int64_t locality, double intensity, double sharpness, double duration,
                                  int64_t device_id) {
    const auto valid_locality = validate_locality(locality);
    if (!valid_locality) {
        return;
    }
    auto *device = find_device(device_id);
    if (!device) {
        return;
    }

    intensity = sanitize_unit(intensity);
    sharpness = sanitize_unit(sharpness);
    duration = sanitize_nonneg(duration, 5.0);
    if (!backend_->play_native_haptic(device->snapshot.backend_slot, *valid_locality, intensity, sharpness, duration)) {
        const auto delay = duration > 0 ? milliseconds(duration) : 50;
        device->haptic_overlay = {haptic_motors(*valid_locality, intensity, sharpness), deadline_after(now_ms_, delay)};
        update_rumble(*device);
    }
    flush_device(*device, true);
}

void DualSenseManager::set_rumble(double weak, double strong, double duration, int64_t device_id) {
    if (auto *device = find_device(device_id)) {
        duration = sanitize_nonneg(duration, 10.0);
        device->base_rumble = {{sanitize_unit(weak), sanitize_unit(strong)}, std::nullopt};
        if (duration > 0) {
            device->base_rumble.expires_at = deadline_after(now_ms_, milliseconds(duration));
        }
        update_rumble(*device);
    }
}

void DualSenseManager::set_lightbar(Rgb color, int64_t device_id) {
    if (auto *device = find_device(device_id)) {
        device->set(device->desired.lightbar, {sanitize_unit(color.r), sanitize_unit(color.g), sanitize_unit(color.b)},
                    DIRTY_LIGHTBAR);
    }
}

void DualSenseManager::set_player_leds(int64_t mask, int64_t device_id) {
    if (in_range(mask, 31)) {
        if (auto *device = find_device(device_id)) {
            device->set(device->desired.player_leds, static_cast<uint8_t>(mask), DIRTY_PLAYER_LEDS);
        }
    }
}

void DualSenseManager::set_player_led_count(int64_t count, int64_t device_id) {
    if (in_range(count, 5)) {
        set_player_leds(player_led_mask(static_cast<int>(count)), device_id);
    }
}

void DualSenseManager::set_mic_led(int64_t mode, int64_t device_id) {
    if (const auto valid_mode = validate_mic_led(mode)) {
        if (auto *device = find_device(device_id)) {
            device->set(device->desired.mic_led, *valid_mode, DIRTY_MIC_LED);
        }
    }
}

bool DualSenseManager::is_touch_active(int64_t finger, int64_t device_id) {
    return in_range(finger, 1) && get_input(device_id).touch[static_cast<std::size_t>(finger)].active;
}

Vec2 DualSenseManager::get_touch_position(int64_t finger, int64_t device_id) {
    if (!in_range(finger, 1)) {
        return {};
    }
    const auto touch = get_input(device_id).touch[static_cast<std::size_t>(finger)];
    return touch.active ? touch.position : Vec2{};
}

bool DualSenseManager::is_touchpad_pressed(int64_t device_id) {
    return get_input(device_id).touchpad_pressed;
}

bool DualSenseManager::is_mute_pressed(int64_t device_id) {
    return get_input(device_id).mute_pressed;
}

Vec3 DualSenseManager::get_accelerometer(int64_t device_id) {
    return get_input(device_id).accelerometer;
}

Vec3 DualSenseManager::get_gyroscope(int64_t device_id) {
    return get_input(device_id).gyroscope;
}

void DualSenseManager::set_background_input(bool enabled) {
    if (ensure_initialized()) {
        backend_->set_background_input(enabled);
    }
}

void DualSenseManager::set_output_route(int64_t route, int64_t device_id) {
    const auto valid_route = validate_route(route);
    if (!valid_route) {
        return;
    }
    auto *device = find_device(device_id);
    if (device && device->route != *valid_route) {
        backend_->on_route_changing(device->snapshot.backend_slot, device->route, *valid_route);
        device->route = *valid_route;
        device->dirty |= device->active;
    }
}

DeviceDiagnostics DualSenseManager::get_diagnostics(int64_t device_id) {
    if (const auto *device = find_device(device_id)) {
        auto diagnostics = backend_->get_device_diagnostics(device->snapshot.backend_slot);
        diagnostics.transport = device->snapshot.transport;
        diagnostics.route = device->route;
        return diagnostics;
    }
    return {};
}

BackendDiagnostics DualSenseManager::get_backend_diagnostics() {
    if (ensure_initialized()) {
        auto diagnostics = backend_->get_backend_diagnostics();
        diagnostics.device_count = get_device_count();
        return diagnostics;
    }
    return {};
}

} // namespace godot_dualsense::core
