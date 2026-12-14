#pragma once

#include "types.h"

namespace godot_dualsense::core {

using TriggerBytes = std::array<uint8_t, kTriggerBytesSize>;
using CommonReport = std::array<uint8_t, kCommonReportSize>;
using UsbOutputReport = std::array<uint8_t, kUsbOutputReportSize>;
using BtOutputReport = std::array<uint8_t, kBtOutputReportSize>;

uint32_t crc32_ieee(const uint8_t *data, std::size_t size);
TriggerBytes encode_trigger(const TriggerEffect &effect);
uint8_t player_led_mask(int count);
CommonReport build_common_output(const OutputState &state, uint32_t dirty_mask);
CommonReport build_lightbar_init_common();
UsbOutputReport build_usb_output(const CommonReport &common);
BtOutputReport build_bt_output(const CommonReport &common, uint8_t seq);
bool decode_usb_input(const uint8_t *data, std::size_t size, InputState &out);
bool decode_bt_input(const uint8_t *data, std::size_t size, InputState &out);

Vec3 hid_accel_to_canonical(int16_t x, int16_t y, int16_t z);
Vec3 hid_gyro_to_canonical(int16_t x, int16_t y, int16_t z);
Vec3 gcmotion_accel_to_canonical(bool has_grav_user, Vec3 gravity, Vec3 user, Vec3 total);

} // namespace godot_dualsense::core
