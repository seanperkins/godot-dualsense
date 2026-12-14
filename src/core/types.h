#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace godot_dualsense::core {

inline constexpr uint16_t kVendorId = 0x054C;
inline constexpr uint16_t kProductIdDualSense = 0x0CE6;
inline constexpr uint16_t kProductIdDualSenseEdge = 0x0DF2;
inline constexpr int kMaxDevices = 16;
inline constexpr std::size_t kTriggerBytesSize = 11;
inline constexpr std::size_t kCommonReportSize = 47;
inline constexpr std::size_t kUsbOutputReportSize = 48;
inline constexpr std::size_t kBtOutputReportSize = 78;
inline constexpr std::size_t kUsbInputMinSize = 64;
inline constexpr std::size_t kBtInputMinSize = 78;

enum class TriggerSide { Left, Right };
enum class TriggerMode { Off, Feedback, Weapon, Vibration, Slope };
enum class HapticLocality { Handles, Left, Right, LeftTrigger, RightTrigger };
enum class MicLedMode { Off, On, Pulse };
enum class Transport { None, Usb, Bluetooth, Unknown };
enum class BatteryState { Unknown, Discharging, Charging, Full };
enum class OutputRoute { Auto, RawHid, Both };

enum DirtyFlags : uint32_t {
    DIRTY_LEFT_TRIGGER = 1u << 0,
    DIRTY_RIGHT_TRIGGER = 1u << 1,
    DIRTY_LIGHTBAR = 1u << 2,
    DIRTY_PLAYER_LEDS = 1u << 3,
    DIRTY_MIC_LED = 1u << 4,
    DIRTY_RUMBLE = 1u << 5,
    DIRTY_ALL = (1u << 6) - 1,
};

inline bool in_range(int64_t value, int64_t max) {
    return value >= 0 && value <= max;
}

template <typename Enum>
inline std::optional<Enum> validate_enum(int64_t value, Enum last) {
    if (!in_range(value, static_cast<int64_t>(last))) {
        return std::nullopt;
    }
    return static_cast<Enum>(value);
}

inline auto validate_side(int64_t value) { return validate_enum(value, TriggerSide::Right); }
inline auto validate_locality(int64_t value) { return validate_enum(value, HapticLocality::RightTrigger); }
inline auto validate_mic_led(int64_t value) { return validate_enum(value, MicLedMode::Pulse); }
inline auto validate_route(int64_t value) { return validate_enum(value, OutputRoute::Both); }

inline double sanitize_nonneg(double value, double max_value) {
    return std::isfinite(value) ? std::clamp(value, 0.0, max_value) : 0.0;
}

inline double sanitize_unit(double value) {
    return sanitize_nonneg(value, 1.0);
}

struct NormalizedRange {
    float start;
    float end;
};

inline NormalizedRange normalize_range(double start, double end) {
    auto s = static_cast<float>(sanitize_unit(start));
    auto e = static_cast<float>(sanitize_unit(end));
    if (e - s < 1e-3f) {
        s = std::min(s, 0.95f);
        e = std::min(1.0f, s + 0.05f);
    }
    return {s, e};
}

struct Vec2 {
    double x = 0;
    double y = 0;
};

struct Vec3 {
    double x = 0;
    double y = 0;
    double z = 0;
};

struct Rgb {
    double r = 0;
    double g = 0;
    double b = 0;

    bool operator==(const Rgb &other) const {
        return r == other.r && g == other.g && b == other.b;
    }
};

struct RumbleState {
    double weak = 0;
    double strong = 0;

    bool operator==(const RumbleState &other) const {
        return weak == other.weak && strong == other.strong;
    }
};

struct TriggerEffect {
    TriggerMode mode = TriggerMode::Off;
    double start = 0;
    double end = 0;
    double strength = 0;
    double end_strength = 0;
    double frequency = 0;

    bool operator==(const TriggerEffect &other) const {
        return mode == other.mode && start == other.start && end == other.end &&
               strength == other.strength && end_strength == other.end_strength &&
               frequency == other.frequency;
    }
};

struct OutputState {
    TriggerEffect left_trigger;
    TriggerEffect right_trigger;
    Rgb lightbar;
    uint8_t player_leds = 0;
    MicLedMode mic_led = MicLedMode::Off;
    RumbleState rumble;
};

struct PendingWriteSlot {
    OutputState pending_state;
    uint32_t pending_dirty = 0;
    bool pending_lightbar_init = false;

    // The backend holds its mailbox lock across this merge.
    void merge_dirty(uint32_t dirty, const OutputState &state) {
        if (dirty & DIRTY_LEFT_TRIGGER) {
            pending_state.left_trigger = state.left_trigger;
        }
        if (dirty & DIRTY_RIGHT_TRIGGER) {
            pending_state.right_trigger = state.right_trigger;
        }
        if (dirty & DIRTY_LIGHTBAR) {
            pending_state.lightbar = state.lightbar;
        }
        if (dirty & DIRTY_PLAYER_LEDS) {
            pending_state.player_leds = state.player_leds;
        }
        if (dirty & DIRTY_MIC_LED) {
            pending_state.mic_led = state.mic_led;
        }
        if (dirty & DIRTY_RUMBLE) {
            pending_state.rumble = state.rumble;
        }
        pending_dirty |= dirty;
    }

    void prune_for_route(uint32_t allowed_mask, bool allow_lightbar_init) {
        const bool preserve_rumble_clear =
            (pending_dirty & DIRTY_RUMBLE) != 0 && pending_state.rumble == RumbleState{};
        pending_dirty &= allowed_mask;
        if (preserve_rumble_clear) {
            pending_dirty |= DIRTY_RUMBLE;
        }
        if (!allow_lightbar_init) {
            pending_lightbar_init = false;
        }
    }
};

constexpr uint32_t macos_raw_hid_mask(OutputRoute route) {
    if (route == OutputRoute::RawHid) {
        return DIRTY_ALL;
    }
    if (route == OutputRoute::Both) {
        return DIRTY_ALL & ~DIRTY_RUMBLE;
    }
    return DIRTY_PLAYER_LEDS | DIRTY_MIC_LED;
}

struct TouchFinger {
    bool active = false;
    Vec2 position;
};

struct InputState {
    std::array<TouchFinger, 2> touch;
    bool touchpad_pressed = false;
    bool mute_pressed = false;
    Vec3 accelerometer;
    Vec3 gyroscope;
    double battery_level = -1;
    BatteryState battery_state = BatteryState::Unknown;
};

struct DeviceDiagnostics {
    std::string backend;
    Transport transport = Transport::None;
    std::string pairing_status;
    std::string hid_status;
    uint64_t raw_sends = 0;
    uint64_t haptics_played = 0;
    std::string last_haptic_error;
    OutputRoute route = OutputRoute::Auto;
};

struct BackendDiagnostics {
    std::string backend;
    bool initialized = false;
    int device_count = 0;
    std::string permission_warning;
    std::string error;
};

} // namespace godot_dualsense::core
