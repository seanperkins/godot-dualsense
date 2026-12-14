#include "core/hid_protocol.h"

#include <algorithm>
#include <cmath>
#include <limits>

using namespace godot_dualsense::core;

void check(bool, const char *, int);
void run_case(const char *, void (*)());
#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

namespace {
void crc_and_framing() {
    const uint8_t reference[] = {'1','2','3','4','5','6','7','8','9'};
    CHECK(crc32_ieee(reference, sizeof(reference)) == 0xCBF43926u);
    CommonReport common{};
    common[0] = 0x0f;
    common[10] = 0x21;
    common[44] = 0xaa;
    common[46] = 0x55;
    auto usb = build_usb_output(common);
    CHECK(usb.size() == 48 && usb[0] == 0x02);
    CHECK(usb[1] == 0x0f && usb[11] == 0x21 && usb[45] == 0xaa && usb[47] == 0x55);
    auto bt = build_bt_output(common, 0x31);
    CHECK(bt.size() == 78 && bt[0] == 0x31 && bt[1] == 0x10 && bt[2] == 0x10);
    CHECK(bt[3] == 0x0f && bt[13] == 0x21 && bt[47] == 0xaa && bt[49] == 0x55);
    CHECK(std::all_of(bt.begin() + 50, bt.begin() + 74, [](auto byte) { return byte == 0; }));
    std::array<uint8_t, 75> bt_crc_input{0xa2};
    std::copy_n(bt.begin(), 74, bt_crc_input.begin() + 1);
    const auto expected_crc = crc32_ieee(bt_crc_input.data(), bt_crc_input.size());
    for (int i = 0; i < 4; ++i) {
        CHECK(bt[74 + i] == static_cast<uint8_t>(expected_crc >> (8 * i)));
    }
    const auto zero_bt = build_bt_output(CommonReport{}, 0x31);
    CHECK(zero_bt[74] == 0x1c && zero_bt[75] == 0xf5 && zero_bt[76] == 0x29 && zero_bt[77] == 0x5f);
}

void triggers() {
    CHECK(encode_trigger({}) == TriggerBytes{0x05});
    TriggerEffect feedback{TriggerMode::Feedback, 1.0, 0, 1.0};
    CHECK(encode_trigger(feedback) == TriggerBytes{0x21, 0, 2, 0, 0, 0, 0x38});
    CHECK(encode_trigger({TriggerMode::Weapon, 0, 1, 1}) == TriggerBytes{0x25, 4, 1, 7});
    CHECK(encode_trigger({TriggerMode::Vibration, 1, 0, 1, 0, 0.5}) ==
          TriggerBytes{0x26, 0, 2, 0, 0, 0, 0x38, 0, 0, 128});
    CHECK(encode_trigger({TriggerMode::Slope, 0, 2.0 / 9.0, 0, 1}) ==
          TriggerBytes{0x21, 6, 0, 0xd8, 1});
    CHECK(encode_trigger({TriggerMode::Slope, 0.99, 1, 0, 1}) == encode_trigger(feedback));
    for (auto mode : {TriggerMode::Feedback, TriggerMode::Weapon, TriggerMode::Vibration, TriggerMode::Slope}) {
        CHECK(encode_trigger({mode}) == TriggerBytes{0x05});
    }
    CHECK(normalize_range(0.5, 0.500000001).end - normalize_range(0.5, 0.500000001).start >= 1e-3f);
    CHECK(normalize_range(0.99999999, 1.0).end - normalize_range(0.99999999, 1.0).start >= 1e-3f);
    CHECK(sanitize_unit(std::numeric_limits<double>::quiet_NaN()) == 0);
    CHECK(sanitize_unit(std::numeric_limits<double>::infinity()) == 0);
    CHECK(sanitize_unit(-std::numeric_limits<double>::infinity()) == 0);
    CHECK(sanitize_unit(1e300) == 1 && sanitize_unit(-2) == 0);
}

void common_output() {
    OutputState state;
    state.lightbar = {1, 0.5, 0};
    state.player_leds = 10;
    state.mic_led = MicLedMode::Pulse;
    state.rumble = {0.25, 0.75};
    state.right_trigger = {TriggerMode::Feedback, 0, 0, 1};
    auto bytes = build_common_output(state, DIRTY_ALL);
    CHECK(bytes[0] == 0x0f && bytes[1] == 0x15 && bytes[2] == 64 && bytes[3] == 191);
    CHECK(bytes[8] == 2 && bytes[10] == 0x21 && bytes[21] == 0x05);
    CHECK(bytes[43] == 0x2a && bytes[44] == 255 && bytes[45] == 128 && bytes[46] == 0);
    CHECK(build_common_output(state, 0) == CommonReport{});
    CommonReport init{};
    init[39] = init[41] = 0x02;
    CHECK(build_lightbar_init_common() == init);
    const std::array<uint8_t, 6> masks{0, 4, 10, 21, 27, 31};
    for (std::size_t i = 0; i < masks.size(); ++i) {
        CHECK(player_led_mask(static_cast<int>(i)) == masks[i]);
    }
    CHECK(player_led_mask(-1) == 0 && player_led_mask(6) == 31);
}

void write16(uint8_t *bytes, int value) {
    auto bits = static_cast<uint16_t>(value);
    bytes[0] = static_cast<uint8_t>(bits);
    bytes[1] = static_cast<uint8_t>(bits >> 8);
}

void sign_input(std::array<uint8_t, 78> &bt) {
    std::array<uint8_t, 75> message{0xa1};
    std::copy_n(bt.begin(), 74, message.begin() + 1);
    const auto crc = crc32_ieee(message.data(), message.size());
    for (int i = 0; i < 4; ++i) {
        bt[74 + i] = static_cast<uint8_t>(crc >> (8 * i));
    }
}

void input_reports() {
    std::array<uint8_t, 64> usb{0x01};
    auto *state = usb.data() + 1;
    state[9] = 6;
    write16(state + 15, 1440);
    write16(state + 17, -1440);
    write16(state + 21, -4096);
    write16(state + 23, 8192);
    write16(state + 25, -32768);
    state[37] = state[38] = state[39] = 0xff;
    state[52] = 0x05;
    InputState decoded;
    CHECK(decode_usb_input(usb.data(), usb.size(), decoded));
    CHECK(decoded.touchpad_pressed && decoded.mute_pressed);
    CHECK(decoded.touch[0].active && decoded.touch[0].position.x == -1 && decoded.touch[0].position.y == 1);
    CHECK(decoded.touch[1].active && decoded.touch[1].position.x == 1 && decoded.touch[1].position.y == -1);
    CHECK(decoded.accelerometer.x == 0.5 && decoded.accelerometer.y == -1 && decoded.accelerometer.z == 4);
    CHECK(std::abs(decoded.gyroscope.x - 1.5707963267948966) < 1e-12);
    CHECK(std::abs(decoded.gyroscope.y + 1.5707963267948966) < 1e-12);
    CHECK(decoded.battery_state == BatteryState::Discharging && std::abs(decoded.battery_level - 0.55) < 1e-6);
    CHECK(!decode_usb_input(usb.data(), 10, decoded));
    CHECK(!decode_usb_input(nullptr, 64, decoded));
    CHECK(!decode_bt_input(nullptr, 78, decoded));
    auto bad_usb_id = usb;
    bad_usb_id[0] = 0x02;
    bad_usb_id[1 + 9] = 0;
    CHECK(!decode_usb_input(bad_usb_id.data(), bad_usb_id.size(), decoded));
    CHECK(decoded.touchpad_pressed && decoded.mute_pressed);

    std::array<uint8_t, 78> bt{0x31, 0xb0};
    std::copy(usb.begin() + 1, usb.end(), bt.begin() + 2);
    bt[2 + 36] = 0x80;
    bt[2 + 52] = 0x1a;
    sign_input(bt);
    CHECK(decode_bt_input(bt.data(), bt.size(), decoded));
    CHECK(decoded.touch[0].active && !decoded.touch[1].active);
    CHECK(decoded.battery_state == BatteryState::Charging && decoded.battery_level == 1);
    CHECK(!decode_bt_input(bt.data(), 60, decoded));
    auto bad_bt_id = bt;
    bad_bt_id[0] = 0x32;
    bad_bt_id[2 + 9] = 0;
    sign_input(bad_bt_id);
    CHECK(!decode_bt_input(bad_bt_id.data(), bad_bt_id.size(), decoded));
    CHECK(decoded.touchpad_pressed && decoded.mute_pressed && decoded.battery_state == BatteryState::Charging);
    bt[11] = 0;
    CHECK(!decode_bt_input(bt.data(), bt.size(), decoded));
    CHECK(decoded.mute_pressed && decoded.battery_state == BatteryState::Charging);
    bt[1] = 0xb2;
    sign_input(bt);
    CHECK(!decode_bt_input(bt.data(), bt.size(), decoded));
    CHECK(decoded.mute_pressed);
    for (auto battery : {0x20, 0x37}) {
        state[52] = static_cast<uint8_t>(battery);
        CHECK(decode_usb_input(usb.data(), usb.size(), decoded));
        CHECK(decoded.battery_state == (battery == 0x20 ? BatteryState::Full : BatteryState::Unknown));
        CHECK(decoded.battery_level == (battery == 0x20 ? 1 : -1));
    }
}

void gc_motion() {
    auto split = gcmotion_accel_to_canonical(true, {0, -1, 0}, {0.25, 0, -0.5}, {5, 6, 7});
    CHECK(split.x == 0.25 && split.y == -1 && split.z == -0.5);
    auto total = gcmotion_accel_to_canonical(false, {5, 6, 7}, {5, 6, 7}, {0.25, -1, -0.5});
    CHECK(total.x == 0.25 && total.y == -1 && total.z == -0.5);
}
}

void run_protocol_tests() {
    run_case("CRC and transport framing", crc_and_framing);
    run_case("trigger encodings and float normalization", triggers);
    run_case("output masks and standalone lightbar initialization", common_output);
    run_case("USB and Bluetooth input decoding", input_reports);
    run_case("GameController accelerometer transforms", gc_motion);
}
