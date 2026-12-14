#include "hid_protocol.h"

namespace godot_dualsense::core {
namespace {

uint32_t crc_update(uint32_t crc, uint8_t byte) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
        crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}

uint32_t crc_bytes(uint32_t crc, const uint8_t *data, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        crc = crc_update(crc, data[i]);
    }
    return crc ^ 0xffffffffu;
}

uint32_t read_le(const uint8_t *data, int count) {
    uint32_t result = 0;
    for (int i = 0; i < count; ++i) {
        result |= static_cast<uint32_t>(data[i]) << (8 * i);
    }
    return result;
}

void write_le(uint8_t *data, int count, uint32_t value) {
    for (int i = 0; i < count; ++i) {
        data[i] = static_cast<uint8_t>(value >> (8 * i));
    }
}

int16_t read_signed_le(const uint8_t *data) {
    const auto bits = static_cast<int32_t>(read_le(data, 2));
    return static_cast<int16_t>(bits >= 0x8000 ? bits - 0x10000 : bits);
}

int quantize(double value, int max) {
    return static_cast<int>(std::round(sanitize_unit(value) * max));
}

TriggerBytes encode_ramp(uint8_t mode, int from, int to, double start_strength, double end_strength) {
    uint32_t active = 0;
    uint32_t strengths = 0;
    for (int i = from; i <= to; ++i) {
        const double fraction = from == to ? 1.0 : static_cast<double>(i - from) / (to - from);
        const int level = quantize(start_strength + fraction * (end_strength - start_strength), 8);
        if (level > 0) {
            active |= 1u << i;
            strengths |= static_cast<uint32_t>(level - 1) << (3 * i);
        }
    }
    if (active == 0) {
        return {0x05};
    }
    TriggerBytes bytes{mode};
    write_le(bytes.data() + 1, 2, active);
    write_le(bytes.data() + 3, 4, strengths);
    return bytes;
}

InputState decode_input(const uint8_t *state) {
    InputState input;
    input.touchpad_pressed = (state[9] & 0x02) != 0;
    input.mute_pressed = (state[9] & 0x04) != 0;
    input.gyroscope = hid_gyro_to_canonical(read_signed_le(state + 15), read_signed_le(state + 17),
                                          read_signed_le(state + 19));
    input.accelerometer = hid_accel_to_canonical(read_signed_le(state + 21), read_signed_le(state + 23),
                                                read_signed_le(state + 25));
    for (std::size_t finger = 0; finger < input.touch.size(); ++finger) {
        const auto *data = state + 32 + 4 * finger;
        const int x = std::min(data[1] | ((data[2] & 0x0f) << 8), 1919);
        const int y = std::min((data[2] >> 4) | (data[3] << 4), 1079);
        input.touch[finger] = {(data[0] & 0x80) == 0, {x * 2.0 / 1919 - 1.0, 1.0 - y * 2.0 / 1079}};
    }

    const int status = state[52] >> 4;
    if (status == 0 || status == 1) {
        input.battery_state = status == 0 ? BatteryState::Discharging : BatteryState::Charging;
        input.battery_level = std::min(1.0, ((state[52] & 0x0f) * 10 + 5) / 100.0);
    } else if (status == 2) {
        input.battery_state = BatteryState::Full;
        input.battery_level = 1.0;
    }
    return input;
}

} // namespace

uint32_t crc32_ieee(const uint8_t *data, std::size_t size) {
    return crc_bytes(0xffffffffu, data, size);
}

TriggerBytes encode_trigger(const TriggerEffect &effect) {
    const double strength = sanitize_unit(effect.strength);
    switch (effect.mode) {
        case TriggerMode::Off:
            return {0x05};
        case TriggerMode::Feedback:
            return encode_ramp(0x21, quantize(effect.start, 9), 9, strength, strength);
        case TriggerMode::Weapon: {
            const int level = quantize(strength, 8);
            if (level == 0) {
                return {0x05};
            }
            const auto range = normalize_range(effect.start, effect.end);
            const int from = std::clamp(quantize(range.start, 9), 2, 7);
            const int to = std::clamp(quantize(range.end, 9), from + 1, 8);
            TriggerBytes bytes{0x25};
            write_le(bytes.data() + 1, 2, (1u << from) | (1u << to));
            bytes[3] = static_cast<uint8_t>(level - 1);
            return bytes;
        }
        case TriggerMode::Vibration: {
            auto bytes = encode_ramp(0x26, quantize(effect.start, 9), 9, strength, strength);
            if (bytes[0] == 0x26) {
                bytes[9] = static_cast<uint8_t>(std::max(1, quantize(effect.frequency, 255)));
            }
            return bytes;
        }
        case TriggerMode::Slope: {
            const auto range = normalize_range(effect.start, effect.end);
            return encode_ramp(0x21, quantize(range.start, 9), quantize(range.end, 9),
                               strength, sanitize_unit(effect.end_strength));
        }
    }
    return {0x05};
}

uint8_t player_led_mask(int count) {
    constexpr std::array<uint8_t, 6> masks{0, 4, 10, 21, 27, 31};
    return masks[std::clamp(count, 0, 5)];
}

CommonReport build_common_output(const OutputState &state, uint32_t dirty_mask) {
    CommonReport bytes{};
    if (dirty_mask & DIRTY_RUMBLE) {
        bytes[0] |= 0x03;
        bytes[2] = static_cast<uint8_t>(quantize(state.rumble.weak, 255));
        bytes[3] = static_cast<uint8_t>(quantize(state.rumble.strong, 255));
    }
    if (dirty_mask & DIRTY_RIGHT_TRIGGER) {
        bytes[0] |= 0x04;
        const auto trigger = encode_trigger(state.right_trigger);
        std::copy(trigger.begin(), trigger.end(), bytes.begin() + 10);
    }
    if (dirty_mask & DIRTY_LEFT_TRIGGER) {
        bytes[0] |= 0x08;
        const auto trigger = encode_trigger(state.left_trigger);
        std::copy(trigger.begin(), trigger.end(), bytes.begin() + 21);
    }
    if (dirty_mask & DIRTY_MIC_LED) {
        bytes[1] |= 0x01;
        bytes[8] = static_cast<uint8_t>(state.mic_led);
    }
    if (dirty_mask & DIRTY_PLAYER_LEDS) {
        bytes[1] |= 0x10;
        bytes[43] = (state.player_leds & 0x1f) | 0x20;
    }
    if (dirty_mask & DIRTY_LIGHTBAR) {
        bytes[1] |= 0x04;
        bytes[44] = static_cast<uint8_t>(quantize(state.lightbar.r, 255));
        bytes[45] = static_cast<uint8_t>(quantize(state.lightbar.g, 255));
        bytes[46] = static_cast<uint8_t>(quantize(state.lightbar.b, 255));
    }
    return bytes;
}

CommonReport build_lightbar_init_common() {
    CommonReport bytes{};
    bytes[39] = 0x02;
    bytes[41] = 0x02;
    return bytes;
}

UsbOutputReport build_usb_output(const CommonReport &common) {
    UsbOutputReport bytes{0x02};
    std::copy(common.begin(), common.end(), bytes.begin() + 1);
    return bytes;
}

BtOutputReport build_bt_output(const CommonReport &common, uint8_t seq) {
    BtOutputReport bytes{0x31, static_cast<uint8_t>((seq & 0x0f) << 4), 0x10};
    std::copy(common.begin(), common.end(), bytes.begin() + 3);
    write_le(bytes.data() + 74, 4, crc_bytes(crc_update(0xffffffffu, 0xa2), bytes.data(), 74));
    return bytes;
}

bool decode_usb_input(const uint8_t *data, std::size_t size, InputState &out) {
    if (!data || size < kUsbInputMinSize || data[0] != 0x01) {
        return false;
    }
    out = decode_input(data + 1);
    return true;
}

bool decode_bt_input(const uint8_t *data, std::size_t size, InputState &out) {
    if (!data || size < kBtInputMinSize || data[0] != 0x31 || (data[1] & 0x02) ||
        read_le(data + 74, 4) != crc_bytes(crc_update(0xffffffffu, 0xa1), data, 74)) {
        return false;
    }
    out = decode_input(data + 2);
    return true;
}

Vec3 hid_accel_to_canonical(int16_t x, int16_t y, int16_t z) {
    return {x / -8192.0, y / -8192.0, z / -8192.0};
}

Vec3 hid_gyro_to_canonical(int16_t x, int16_t y, int16_t z) {
    constexpr double scale = 3.14159265358979323846 / (180.0 * 16.0);
    return {x * scale, y * scale, z * scale};
}

Vec3 gcmotion_accel_to_canonical(bool has_grav_user, Vec3 gravity, Vec3 user, Vec3 total) {
    if (has_grav_user) {
        return {gravity.x + user.x, gravity.y + user.y, gravity.z + user.z};
    }
    return total;
}

} // namespace godot_dualsense::core
