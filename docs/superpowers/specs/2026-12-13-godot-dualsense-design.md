# Standalone Open-Source Godot 4.7 DualSense GDExtension (`godot-dualsense`) — Design Specification

- **Repository:** `/Users/sean/sites/godot-dualsense` (MIT License)
- **Godot Addon Path:** `addons/godot_dualsense/`
- **Target Engine:** Godot 4.7+ (`compatibility_minimum = "4.3"`, built against `godot --headless --dump-extension-api`)
- **Target Platforms (v1):**
  - macOS Universal (`arm64` + `x86_64`) via `GameController` + `CoreHaptics` + `IOKit` Raw HID
  - Linux (`x86_64`) via static-linked `hidapi` (`hidraw`)
  - Windows (`x86_64`) via static-linked `hidapi` (`hid` / `setupapi`)
  - Headless / No-Hardware fallback (safe no-op + injectable mock backend for native & GUT tests)
- **First-Party Consumers Migrated in Scope:**
  - `/Users/sean/sites/robot-battler` (replaces `native/dualsense_triggers` + `addons/dualsense_triggers`)
  - `/Users/sean/sites/dualsense-defusal` (replaces `DefusalBridge` localhost UDP helper with direct GDExtension calls in `game/scripts/pad.gd`)

---

## 1. Goals & Non-Goals

### Goals
1. Deliver a clean, zero-runtime-dependency, MIT-licensed Godot 4.7+ GDExtension exposing the full non-audio Sony DualSense (PID `0x0CE6`) and DualSense Edge (PID `0x0DF2`) feature set over USB and Bluetooth:
   - Adaptive triggers (`off`, `feedback`, `weapon`, `vibration`, `slope`) on L2 & R2
   - Localized haptics (`handles`, `left`, `right`, `left_trigger`, `right_trigger` via CoreHaptics on macOS; mapped timed dual-motor rumble on Linux/Windows) + direct `set_rumble`
   - Lightbar RGB (`Color`), 5 player indicator LEDs (raw bitmask + PS5 symmetric `0..5` helper), mic-mute LED (`off`, `on`, `pulse`)
   - Dual-finger touchpad (`touch0`, `touch1` in `[-1, 1]` y-up + touchpad click)
   - Motion sensors (accelerometer in `g`, gyroscope in `rad/s`)
   - Battery level (`0..1` or `-1` unknown), battery charging state, connection transport (`USB` vs `Bluetooth`), and multi-controller support
2. Isolate 100% of the DualSense HID wire protocol, CRC32, trigger math, input parsing, and desired-state diffing in a dependency-free C++17 core (`src/core/`) verified by native C++ unit tests on all 3 OSes without physical hardware.
3. Provide a single Engine singleton (`DualSense`) that is safe in headless Godot, never crashes or leaks objects on shutdown, always resets connected controllers on exit so triggers/rumble are never left stuck, and emits signals strictly on Godot's main thread inside `poll()`.
4. Ship GitHub Actions CI + release packaging (universal macOS `.dylib`, Linux `.so`, Windows `.dll`, zip artifact ready for Godot Asset Library) and an interactive Godot 4.7 hardware bench demo + headless GUT test suite.
5. Migrate both `robot-battler` and `dualsense-defusal` onto `addons/godot_dualsense/` with all existing tests passing.

### Non-Goals (Explicitly Out of Scope for v1)
- Controller built-in speaker audio routing or Bluetooth Opus-in-HID speaker/microphone streaming (avoids `libopus` / CoreAudio / WASAPI / PulseAudio coupling in the GDExtension).
- Replacing Godot's built-in `Input` joypad stick/button mapping for standard gameplay (standard buttons/sticks remain accessible via Godot's `Input`, while DualSense-specific features — triggers, localized haptics, LEDs, lightbar, dual-finger touchpad, IMU, battery, transport — are served by `DualSense`).
- Mobile platforms (iOS / Android) or Web/WASM exports in v1.

---

## 2. Architecture & Component Boundaries

```
┌──────────────────────────────────────────────────────────────────────────┐
│ Godot 4.7+ GDScript / C# Game Code                                       │
│   Engine singleton: DualSense   (optional Node helper: DualSensePoller)  │
└────────────────────────────────────┬─────────────────────────────────────┘
                                     │
┌────────────────────────────────────▼─────────────────────────────────────┐
│ GDExtension Binding Layer (src/godot/)                                   │
│   dualsense_singleton.h/.cpp, register_types.cpp                         │
│   - Registers Engine singleton "DualSense" at SCENE level                │
│   - Converts Godot types (Color, Vector2, Vector3, Dictionary, signals)  │
│   - Owns DualSenseManager; resets & unregisters cleanly on teardown      │
└────────────────────────────────────┬─────────────────────────────────────┘
                                     │
┌────────────────────────────────────▼─────────────────────────────────────┐
│ Pure C++17 Core (src/core/) — ZERO Godot / OS headers                    │
│   types.h           Enums, structs, safe numeric sanitization (NaN/Inf)  │
│   hid_protocol.h/.cpp  Trigger encoding (0x05/0x21/0x25/0x26 + slope),   │
│                        USB 0x02 & BT 0x31+CRC32 output builders,         │
│                        USB 0x01 & BT 0x31 input parsers, LED masks       │
│   backend.h         Abstract DualSenseBackend interface + MockBackend    │
│   manager.h/.cpp    Multi-device slot table, state diffing, rumble       │
│                     timers, connect/disconnect event queue, reset_all()  │
└───────────┬──────────────────────────┬───────────────────────┬───────────┘
            │                          │                       │
┌───────────▼──────────┐ ┌─────────────▼──────────┐ ┌──────────▼──────────┐
│ macOS Backend        │ │ Linux/Windows Backend  │ │ Null/Mock Backend   │
│ src/platform/        │ │ src/platform/          │ │ src/core/backend.h  │
│ macos_backend.mm     │ │ hidapi_backend.cpp     │ │ + null_backend.cpp  │
│ - GameController     │ │ - Static hidapi 0.14   │ │ - No-op headless /  │
│ - CoreHaptics        │ │ - VID 0x054C, PIDs     │ │   deterministic     │
│ - IOKit Raw HID      │ │   0x0CE6 & 0x0DF2      │ │   unit/GUT testing  │
└──────────────────────┘ └────────────────────────┘ └─────────────────────┘
```

### Key Architectural Invariants
1. **Strict header isolation:** Nothing in `src/core/` may `#include` any Godot (`godot_cpp/...`), Apple (`Foundation`, `GameController`, `IOKit`), `hidapi`, or OS-specific header. `src/core/` compiles as a standalone static library `dualsense_core` that links directly into both the native C++ test runner and the GDExtension shared library.
2. **Main-thread signal safety:** Backends never invoke Godot `emit_signal` from background threads or OS callbacks. Instead, `DualSenseManager::poll(now_ms)` pulls device changes and returns structured `DeviceEvent` records (`Connected`, `Disconnected`), which `DualSense::poll()` emits on Godot's main thread.
3. **NaN / Inf / Range safety:** Every floating-point input passes through `sanitize_unit(double v)` (`std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0`) or `sanitize_nonneg(double v, double max_v)` before reaching protocol encoding or OS frameworks. Invalid `device_id`, `side`, `finger`, or enum values are safe no-ops returning documented defaults.
4. **Deterministic device IDs:** Connected devices receive the lowest unused non-negative integer `device_id` (`0, 1, 2, ...`). When a single controller unplugs and reconnects, it reclaims `0` (emitting `device_disconnected(0)` then `device_connected(0)`), and its cached output state is cleared so desired settings are re-applied cleanly.
5. **Safe teardown guarantee:** On `DualSenseManager::shutdown()` (invoked by `uninitialize_module` and destructor), every connected controller receives an explicit reset packet (triggers `Off`, rumble `0/0`, player LEDs `0`, mic LED `Off`, neutral blue lightbar `(0, 0, 76)` or off) before closing handles and releasing CoreHaptics engines.

---

## 3. DualSense Wire Protocol Specification (`src/core/hid_protocol.*`)

### 3.1 Supported Hardware IDs
- Vendor ID: `0x054C` (Sony Interactive Entertainment)
- Product IDs: `0x0CE6` (DualSense), `0x0DF2` (DualSense Edge)

### 3.2 Trigger Effect Encoding (11-byte block)
All positions and strengths are sanitized to `[0.0, 1.0]`.
Helper quantization:
- `zone(p) = clamp(int(round(p * 9.0)), 0, 9)` (10 discrete trigger zones `0..9`)
- `level(s) = clamp(int(round(s * 8.0)), 0, 8)` (0 = off, 1..8 = encoded strength `0..7`)

1. **Off (`mode = 0x05`):**
   - `d[0] = 0x05`, `d[1..10] = 0`.
2. **Feedback (`mode = 0x21`):**
   - `s = level(strength)`; if `s == 0`, return `Off`.
   - For `i = zone(start)..9`: set bit `i` in `uint16_t active`, pack `(s - 1)` into bits `3 * i .. 3 * i + 2` of `uint32_t strengths`.
   - `d[0] = 0x21`, `d[1..2] = active` (LE), `d[3..6] = strengths` (LE), `d[7..10] = 0`.
3. **Weapon (`mode = 0x25`):**
   - `s = level(strength)`; if `s == 0`, return `Off`.
   - `from = clamp(zone(start), 2, 7)`
   - `to = clamp(zone(end), from + 1, 8)`
   - `zones = uint16_t((1u << from) | (1u << to))`
   - `d[0] = 0x25`, `d[1..2] = zones` (LE), `d[3] = uint8_t(s - 1)`, `d[4..10] = 0`.
4. **Vibration (`mode = 0x26`):**
   - `s = level(amplitude)`; if `s == 0`, return `Off`.
   - Pack `active` (`d[1..2]`) and `strengths` (`d[3..6]`) identically to `Feedback` with `d[0] = 0x26`.
   - `d[9] = uint8_t(clamp(int(round(sanitize_unit(frequency) * 255.0)), 1, 255))`.
5. **Slope (`mode = 0x21` multi-zone linear ramp):**
   - `from = zone(start)`, `to = max(from, zone(end))`.
   - For each zone `i` in `[from, to]`:
     - `t = (to == from) ? 1.0 : double(i - from) / double(to - from)`
     - `zi = level(start_strength + t * (end_strength - start_strength))`
     - If `zi > 0`: set bit `i` in `active`, pack `(zi - 1)` into bits `3 * i .. 3 * i + 2` of `strengths`.
   - Resistance ramps linearly across `[from, to]` and holds `end_strength` for zones `(to, 9]` (matching Apple's `setModeSlopeFeedback(startPosition:endPosition:startStrength:endStrength:)` continuous feedback semantics). If `active == 0`, return `Off`.
   - *(On macOS `GameController`, native `setModeSlopeFeedbackWithStartPosition:endPosition:startStrength:endStrength:` is also invoked when `apple` routing is enabled.)*

### 3.3 Output Reports (Common 47-Byte Block, USB `0x02`, Bluetooth `0x31`)
`OutputState` carries optional fields (`rumble`, `left_trigger`, `right_trigger`, `lightbar`, `player_leds`, `mic_led`).
Common 47-byte block `b[0..46]`:
- If `rumble` present:
  - `b[0] |= 0x01 | 0x02` (compatible vibration + motor control)
  - `b[2] = uint8_t(round(sanitize_unit(weak) * 255.0))` (right/weak high-freq motor)
  - `b[3] = uint8_t(round(sanitize_unit(strong) * 255.0))` (left/strong low-freq motor)
- If `right_trigger` present: `b[0] |= 0x04`, copy 11 bytes to `b[10..20]`.
- If `left_trigger` present: `b[0] |= 0x08`, copy 11 bytes to `b[21..31]`.
- If `mic_led` present: `b[1] |= 0x01`, `b[8] = static_cast<uint8_t>(mic_led)` (`0=off, 1=on, 2=pulse`).
- If `lightbar` present: `b[1] |= 0x04`, `b[44] = r`, `b[45] = g`, `b[46] = b`.
- If `player_leds` present: `b[1] |= 0x10`, `b[43] = (mask & 0x1F) | 0x20` (bit 5 = instant update, no fade).
- PS5 symmetric player LED mask helper `player_led_mask(count)`:
  - `<=0 -> 0b00000`, `1 -> 0b00100`, `2 -> 0b01010`, `3 -> 0b10101`, `4 -> 0b11011`, `>=5 -> 0b11111`.

Transport framing:
- **USB (`48` bytes):** `[0x02] + common[0..46]`.
- **Bluetooth (`78` bytes):**
  - Header `[0x31, uint8_t((seq & 0x0F) << 4), 0x10]` + `common[0..46]` + 24 zero bytes = 74-byte `body`.
  - Append 4-byte little-endian IEEE CRC32 (polynomial `0xEDB88320`, initial `0xFFFFFFFF`, final XOR `0xFFFFFFFF`) computed over `[0xA2] + body[0..73]`.

### 3.4 Input Report Decoding (USB `0x01` & Bluetooth `0x31`)
Shared payload view `s` of at least 53 bytes:
- **USB `0x01`:** requires `len >= 54 && buf[0] == 0x01`; `s = buf + 1`.
- **Bluetooth `0x31`:** requires `len >= 55 && buf[0] == 0x31 && (buf[1] & 0x02) == 0` (rejects BT mic/audio frames where bit 1 is set); when `len >= 78`, verify little-endian CRC32 over `[0xA1] + buf[0..73]` matches `buf[74..77]` (rejecting corrupted BT packets); `s = buf + 2`.
- Short BT `0x01` reports (`len < 54` on BT) return `false` cleanly.

Decoded fields from `s[0..52]`:
- **Touchpad button:** `touchpad_pressed = (s[9] & 0x02) != 0`, `mute_pressed = (s[9] & 0x04) != 0`.
- **Gyroscope (`rad/s`):** 3 little-endian `int16_t` at `s[15..16]`, `s[17..18]`, `s[19..20]`, scaled by `(1.0 / 1024.0) * (pi / 180.0)` (matching `dualsense-defusal/Core/Sources/DualSenseCore/InputReport.swift` and `hid-playstation` nominal scale).
- **Accelerometer (`g`):** 3 little-endian `int16_t` at `s[21..22]`, `s[23..24]`, `s[25..26]`, scaled by `1.0 / 8192.0`.
- **Touchpad fingers (`touch[0]` at `s[32..35]`, `touch[1]` at `s[36..39]`):**
  - `active = (s[i] & 0x80) == 0`
  - `raw_x = uint16_t(s[i+1]) | (uint16_t(s[i+2] & 0x0F) << 8)` (clamped `0..1919`)
  - `raw_y = uint16_t(s[i+2] >> 4) | (uint16_t(s[i+3]) << 4)` (clamped `0..1079`)
  - `x = (raw_x / 1919.0) * 2.0 - 1.0`, `y = 1.0 - (raw_y / 1079.0) * 2.0` (`[-1, 1]`, y-up).
- **Battery (`s[52]`):**
  - `raw_level = s[52] & 0x0F` (0..10), `raw_status = (s[52] >> 4) & 0x0F`
  - `raw_status == 0x0`: `BatteryState::Discharging`, `level = min(1.0f, (raw_level * 10 + 5) / 100.0f)`
  - `raw_status == 0x1`: `BatteryState::Charging`, `level = min(1.0f, (raw_level * 10 + 5) / 100.0f)`
  - `raw_status == 0x2`: `BatteryState::Full`, `level = 1.0f`
  - Otherwise: `BatteryState::Unknown`, `level = -1.0f`.

---

## 4. OS Backends (`src/platform/`)

### 4.1 macOS Backend (`macos_backend.mm`, Objective-C++17 with ARC)
Links `-framework Foundation -framework GameController -framework CoreHaptics -framework IOKit`.
- Sets `GCController.shouldMonitorBackgroundEvents = YES` on init so triggers/inputs work even across focus changes.
- **Discovery & Pairing:**
  - Enumerates DualSense controllers from `GCController.controllers` (`[c.physicalInputProfile isKindOfClass:GCDualSenseGamepad.class]`) and from `IOHIDManager` (matching VID `0x054C`, PIDs `0x0CE6`, `0x0DF2`, `kIOHIDOptionsTypeNone`).
  - Pairs each `GCDualSenseGamepad` with its matching `IOHIDDevice` (via `kIOHIDTransportKey` + stable enumeration order / unique serial when present, gracefully tolerating `IOHIDDevice` appearing slightly after `GCController` or having no `IOHIDManager` permission).
  - Enables `controller.motion.sensorsActive = YES` whenever `sensorsRequireManualActivation` is true.
- **Input Polling:**
  - Reads `touchpadPrimary`, `touchpadSecondary` (treating exact `(0, 0)` as lifted finger per Apple's `GCControllerDirectionPad` contract), `touchpadButton.isPressed`, `motion.acceleration`, `motion.rotationRate`, `battery.batteryLevel`, and `battery.batteryState` via `GameController`.
  - Reads `kIOHIDTransportKey` (`"Bluetooth"` vs `"USB"`) via `IOKit` to report `Transport::Bluetooth` or `Transport::Usb`.
- **Output Routing (`ROUTE_BOTH` default, `ROUTE_SYSTEM`, `ROUTE_RAW_HID`):**
  - **Adaptive triggers & lightbar:** Sent via `GameController` (`GCDualSenseAdaptiveTrigger` `setModeOff` / `setModeFeedback` / `setModeWeapon` / `setModeVibration` / `setModeSlopeFeedback` and `controller.light.color`) when route is `BOTH` or `SYSTEM`; sent via `IOKit` raw HID (`IOHIDDeviceSetReport` USB `0x02` or BT `0x31+CRC32`) when route is `BOTH` or `RAW_HID`.
  - **Player LEDs & Mic LED:** Always sent via `IOKit` raw HID (since `GameController` does not expose them).
  - **Localized Haptics (`play_haptic`):** Lazily creates & caches per-`(device, GCHapticsLocality)` `CHHapticEngine` (`handles`, `leftHandle`, `rightHandle`, `leftTrigger`, `rightTrigger`), playing `CHHapticEventTypeHapticTransient` when `duration <= 0` and `CHHapticEventTypeHapticContinuous` when `duration > 0` (`duration` clamped to `[0, 5.0]` seconds). Records `haptics_played`, `last_haptic_error`, and `supported_localities` for diagnostics.
  - **Direct Rumble (`set_rumble`):** On macOS, drives `GCHapticsLocalityLeftHandle` (strong, sharpness `0.15`) & `GCHapticsLocalityRightHandle` (weak, sharpness `0.85`) via CoreHaptics when `route != RAW_HID`, OR raw HID rumble bytes (`b[0] |= 0x03`, `b[2] = weak`, `b[3] = strong`) when `route == RAW_HID`. `duration <= 0` runs continuously until `set_rumble(0, 0)` or `reset()`; positive `duration` is clamped to `[0, 10.0]` seconds and auto-stopped by `DualSenseManager::poll()`.
  - **Per-device dedup:** Only sends `IOKit` reports or `GameController` trigger/light mutations when the effective state actually changes (or on forced reset/reconnect). On `IOHIDDeviceSetReport` error, drops the stale `IOHIDDevice` reference cleanly so the next poll re-acquires or disconnects without leaking.

### 4.2 Linux & Windows Backend (`hidapi_backend.cpp`)
Uses static-linked `hidapi` (pinned `v0.14.0` via CMake `FetchContent` with `HIDAPI_WITH_LIBUSB=OFF` on Linux to use kernel `hidraw`, and native `hid`/`setupapi` on Windows).
- **Discovery:** Periodically scans `hid_enumerate(0x054C, 0x0000)` filtered to PIDs `0x0CE6` and `0x0DF2` (every ~250ms in `poll()`, not every 16ms frame, avoiding enumeration stutter!), deduplicating by stable device `path`.
- **Transport Detection & BT Mode Activation:**
  - Uses `hid_device_info::bus_type` (`HID_API_BUS_USB` vs `HID_API_BUS_BLUETOOTH`, available in `hidapi 0.14+`), falling back to reading feature report `0x05` (length 41) to trigger full Bluetooth `0x31` input reports on connect.
- **Non-Blocking Input Drain:** Opens with `hid_set_nonblocking(dev, 1)`. Each `poll()` reads up to 64 pending reports into a 78-byte buffer and decodes the latest valid `0x01`/`0x31` report via `src/core/hid_protocol.cpp`.
- **Outputs:**
  - Sends USB `0x02` (48B) or BT `0x31` (78B + CRC32 + per-device monotonic 4-bit sequence counter) via `hid_write` whenever desired output state changes (triggers, lightbar, player LEDs, mic LED, rumble).
  - **`play_haptic` fallback:** Maps localized haptics cleanly to dual-motor rumble:
    - `LOCALITY_LEFT` / `LOCALITY_LEFT_TRIGGER` → `strong = intensity`, `weak = intensity * sharpness * 0.4`
    - `LOCALITY_RIGHT` / `LOCALITY_RIGHT_TRIGGER` → `weak = intensity`, `strong = intensity * (1 - sharpness) * 0.4`
    - `LOCALITY_HANDLES` → `strong = intensity * (1 - 0.5 * sharpness)`, `weak = intensity * (0.5 + 0.5 * sharpness)`
    - `duration <= 0` uses a 50ms transient pulse; `DualSenseManager` tracks the deadline and zeroes rumble automatically in `poll()` once expired.
- **Disconnect Handling:** If `hid_read` or `hid_write` returns `< 0`, closes the handle and marks the device disconnected so `DualSenseManager` emits `device_disconnected(id)` cleanly.

### 4.3 Null / Mock Backend
- `NullBackend` compiles on unsupported platforms or when hardware backends are disabled, reporting 0 devices with zero overhead.
- `MockBackend` (in `src/core/`) allows native C++ tests to simulate connect/disconnect, multi-controller slot reuse, USB vs BT framing, raw input report injection, rumble expiry, and teardown reset verification.

---

## 5. Public GDScript / GDExtension API (`DualSense` Singleton)

Registered at `MODULE_INITIALIZATION_LEVEL_SCENE` via `Engine::get_singleton()->register_singleton("DualSense", singleton)`.

### Enums (bound as class constants on `DualSense`)
- `TriggerSide`: `TRIGGER_LEFT = 0`, `TRIGGER_RIGHT = 1`
- `HapticLocality`: `LOCALITY_HANDLES = 0`, `LOCALITY_LEFT = 1`, `LOCALITY_RIGHT = 2`, `LOCALITY_LEFT_TRIGGER = 3`, `LOCALITY_RIGHT_TRIGGER = 4`
- `MicLedMode`: `MIC_LED_OFF = 0`, `MIC_LED_ON = 1`, `MIC_LED_PULSE = 2`
- `Transport`: `TRANSPORT_NONE = 0`, `TRANSPORT_USB = 1`, `TRANSPORT_BLUETOOTH = 2`
- `BatteryState`: `BATTERY_UNKNOWN = 0`, `BATTERY_DISCHARGING = 1`, `BATTERY_CHARGING = 2`, `BATTERY_FULL = 3`
- `OutputRoute`: `ROUTE_BOTH = 0`, `ROUTE_SYSTEM = 1`, `ROUTE_RAW_HID = 2`

### Signals
- `device_connected(device_id: int)`
- `device_disconnected(device_id: int)`

### Methods (all `device_id: int = 0` default, all safe no-ops when disconnected)
| Category | Signature | Notes |
|---|---|---|
| Lifecycle | `poll() -> void` | Pumps backends, ticks timed rumble, flushes dirty outputs, emits connect/disconnect signals on main thread |
| Discovery | `is_connected(device_id: int = 0) -> bool` | True if a DualSense occupies `device_id` |
| Discovery | `get_device_count() -> int` | Count of connected DualSense controllers |
| Discovery | `get_device_ids() -> PackedInt32Array` | Sorted active device IDs |
| Discovery | `get_device_name(device_id: int = 0) -> String` | Empty string if disconnected |
| Discovery | `get_transport(device_id: int = 0) -> int` | `TRANSPORT_*` enum |
| Battery | `get_battery_level(device_id: int = 0) -> float` | `[0.0, 1.0]` or `-1.0` if unknown |
| Battery | `get_battery_state(device_id: int = 0) -> int` | `BATTERY_*` enum |
| Triggers | `set_trigger_off(side: int, device_id: int = 0) -> void` | Releases resistance |
| Triggers | `set_trigger_feedback(side: int, start: float, strength: float, device_id: int = 0) -> void` | Continuous resistance from `start` |
| Triggers | `set_trigger_weapon(side: int, start: float, end: float, strength: float, device_id: int = 0) -> void` | Crisp snap resistance between `start` and `end` |
| Triggers | `set_trigger_vibration(side: int, start: float, amplitude: float, frequency: float, device_id: int = 0) -> void` | Trigger motor buzz |
| Triggers | `set_trigger_slope(side: int, start: float, end: float, start_strength: float, end_strength: float, device_id: int = 0) -> void` | Linearly ramping resistance across `[start, end]` |
| Haptics | `play_haptic(locality: int, intensity: float, sharpness: float, duration: float = 0.0, device_id: int = 0) -> void` | CoreHaptics on macOS; timed rumble fallback on Linux/Windows |
| Rumble | `set_rumble(weak: float, strong: float, duration: float = 0.0, device_id: int = 0) -> void` | Direct dual-motor rumble (`duration <= 0` = continuous until cleared) |
| Lights | `set_lightbar(color: Color, device_id: int = 0) -> void` | RGB lightbar color |
| Lights | `set_player_leds(mask: int, device_id: int = 0) -> void` | 5-bit mask (`bit 0` leftmost .. `bit 4` rightmost) |
| Lights | `set_player_led_count(count: int, device_id: int = 0) -> void` | Symmetric PS5 pattern for `0..5` |
| Lights | `set_mic_led(mode: int, device_id: int = 0) -> void` | `MIC_LED_*` enum |
| Touchpad | `is_touch_active(finger: int = 0, device_id: int = 0) -> bool` | `finger` in `{0, 1}` |
| Touchpad | `get_touch_position(finger: int = 0, device_id: int = 0) -> Vector2` | `[-1, 1]` y-up; `Vector2.ZERO` when inactive |
| Touchpad | `is_touchpad_pressed(device_id: int = 0) -> bool` | Physical touchpad click |
| Motion | `get_accelerometer(device_id: int = 0) -> Vector3` | Acceleration in `g` |
| Motion | `get_gyroscope(device_id: int = 0) -> Vector3` | Angular velocity in `rad/s` |
| Control | `reset(device_id: int = 0) -> void` | Releases triggers, stops rumble, clears LEDs, resets lightbar |
| Control | `reset_all() -> void` | Resets all connected devices |
| Diagnostics | `set_output_route(route: int, device_id: int = 0) -> void` | `ROUTE_*` enum (effective on macOS; ignored on HID-only backends) |
| Diagnostics | `get_diagnostics(device_id: int = 0) -> Dictionary` | `{backend, transport, hid_status, raw_sends, haptics_played, last_haptic_error, route}` |

### Optional Autoload Helper (`addons/godot_dualsense/`)
- `addons/godot_dualsense/godot_dualsense.gdextension`: maps `macos.debug`/`macos.release`, `linux.debug.x86_64`/`linux.release.x86_64`, `windows.debug.x86_64`/`windows.release.x86_64`.
- `addons/godot_dualsense/plugin.cfg` & `addons/godot_dualsense/plugin.gd`: optional EditorPlugin that registers a 6-line `DualSensePoller` autoload (`func _process(_delta: float) -> void: DualSense.poll()`) for drag-and-drop convenience; projects that already poll in their own autoload/node (`robot-battler`, `dualsense-defusal`) can call `DualSense.poll()` directly without enabling the EditorPlugin.

---

## 6. Build System, CI, Packaging & Testing

### 6.1 CMake (`CMakeLists.txt`)
- C++17 (`OBJCXX` enabled on `APPLE`).
- Options:
  - `DUALSENSE_BUILD_GDEXTENSION=ON` (requires `godot-cpp` path or FetchContent)
  - `DUALSENSE_BUILD_TESTS=ON` (builds pure C++17 test executable `dualsense_core_tests` against `dualsense_core` — works even with `DUALSENSE_BUILD_GDEXTENSION=OFF` for ultra-fast protocol TDD!)
- macOS builds universal `arm64;x86_64` with `CMAKE_OSX_DEPLOYMENT_TARGET=11.0`, `-fobjc-arc`, `-Wl,-dead_strip`, hidden symbol visibility, outputting `libgodot_dualsense.macos.dylib`.
- Linux builds `libgodot_dualsense.linux.x86_64.so` statically linking `hidapi` (`hidraw`).
- Windows builds `godot_dualsense.windows.x86_64.dll` statically linking `hidapi`.
- Local `scripts/build.sh` mirrors `robot-battler`'s proven workflow: checks/clones matching `godot-cpp`, dumps `extension_api.json` via `godot --headless --dump-extension-api`, runs CMake Release build + CTest (`dualsense_core_tests`), strips & ad-hoc codesigns the universal macOS `.dylib` into `addons/godot_dualsense/bin/`, and verifies with `lipo -info`.
- Compiled binaries (`addons/godot_dualsense/bin/*.dylib`, `*.so`, `*.dll`) and build directories (`build/`, `.tmp/`, `third_party/godot-cpp/`) are gitignored in `godot-dualsense` (distributed via GitHub Releases zips); game repos (`robot-battler`, `dualsense-defusal`) install the built `addons/godot_dualsense/` folder locally just as `robot-battler` previously shipped `addons/dualsense_triggers/`.

### 6.2 GitHub Actions (`.github/workflows/ci.yml` & `release.yml`)
- **CI (`ci.yml`):** 3-OS matrix (`macos-14`, `ubuntu-latest`, `windows-latest`):
  - Builds `dualsense_core` + runs `ctest --output-on-failure` on all 3 OSes.
  - Builds the GDExtension shared library on all 3 OSes (using pinned `godot-cpp` release branch/tag).
  - On Linux/macOS with Godot 4.7, runs headless GUT test suite on `demo/` verifying zero `SCRIPT ERROR`, zero `Parse Error`, and nonzero passing assertions.
- **Release (`release.yml`):** On `v*` tag push, builds all 3 OS binaries, assembles a single `godot-dualsense-<tag>.zip` containing `addons/godot_dualsense/` (with all 3 platform binaries, `.gdextension`, `plugin.cfg`, `LICENSE`, `README.md`), and publishes a GitHub Release ready for the Godot Asset Library.

### 6.3 Demo Bench & Test Suite
- **`tests/cpp/`:** Native C++ unit tests covering:
  - IEEE CRC32 test vectors & Bluetooth `0x31` output CRC signing (`0xA2` prefix)
  - All 5 trigger effect encodings (`off`, `feedback`, `weapon`, `vibration`, `slope`), boundary clamping, `strength == 0` → `Off`, NaN/Inf sanitization
  - USB `0x02` (48B) & BT `0x31` (78B) output framing, player LED bitmasks & `0..5` helper, mic LED modes, lightbar & rumble flags
  - USB `0x01` & BT `0x31` input decoding (touchpad dual-finger coordinates & inactive bit, accel/gyro signed int16 scaling, battery level/charging states, BT mic-frame rejection, corrupted BT CRC32 rejection, short packet rejection)
  - `DualSenseManager`: connect/disconnect lifecycle, lowest-unused ID reuse, multi-controller isolation, state deduplication (unchanged calls do not re-send), timed rumble auto-expiry in `poll()`, and `shutdown()`/`reset_all()` sending off/zero state to every device.
- **`demo/`:** Godot 4.7 project (`project.godot`) with:
  - Interactive `bench.tscn` / `bench.gd` scene to live-test every trigger mode, CoreHaptics locality, lightbar, player LEDs, mic LED, touchpad visualizer, gyro/accel readout, battery, and diagnostics.
  - Headless Godot test runner (`scripts/run_godot_tests.sh` using the `godot-project-workflow` pattern: foreground execution, `HOME=` temp override, hard failure on `SCRIPT ERROR` / `Parse Error` / zero tests) testing that the `DualSense` singleton loads in Godot 4.7, exposes all expected methods/constants/signals, handles missing hardware cleanly without crashing, and tears down with zero leaked instances.

---

## 7. Consumer Migrations

### 7.1 `robot-battler` (`/Users/sean/sites/robot-battler`)
1. Copy built `addons/godot_dualsense/` into `robot-battler/addons/godot_dualsense/` and remove `addons/dualsense_triggers/` and `native/dualsense_triggers/`.
2. Update `arena/controller_feedback.gd`:
   - Switch backend resolution from `ClassDB.instantiate(&"DualSenseTriggers")` to `Engine.get_singleton(&"DualSense")` (keeping injectable `_backend` / static `_apply_to_backend` so existing `FakeBackend` unit tests remain fast and hardware-free!).
   - Call `backend.call("poll")` in `_process` (or `_ready` + `_process`) and map `set_trigger_off`, `set_trigger_feedback`, `set_trigger_weapon`, `set_trigger_vibration` (and `set_trigger_slope` if added later) cleanly onto `DualSense`.
   - Keep `is_connected(0)` check for `_can_send_triggers()`.
   - Keep existing `Input.start_joy_vibration` / `Input.set_joy_light` behavior intact for generic controllers, while allowing `DualSense` lightbar fallback if desired (or preserving exact `sent_count` semantics for existing tests!).
3. Update `tests/integration/test_controller_feedback.gd` for the new `DualSense` method names (`set_trigger_off`, `set_trigger_feedback`, `set_trigger_weapon`, `set_trigger_vibration`) and add a test confirming `Engine.has_singleton(&"DualSense")` loads cleanly in Godot 4.7.
4. Update `tools/build_dualsense_ext.sh` to build/sync from `/Users/sean/sites/godot-dualsense` (with override via `GODOT_DUALSENSE_DIR`).
5. Run `robot-battler`'s full test suite (`tools/run_tests.sh`) and verify 0 failures and 0 `SCRIPT ERROR`s.

### 7.2 `dualsense-defusal` (`/Users/sean/sites/dualsense-defusal`)
1. Copy built `addons/godot_dualsense/` into `dualsense-defusal/game/addons/godot_dualsense/`.
2. Refactor `game/scripts/pad.gd`:
   - Remove UDP socket (`_out`, `_in`) and `DefusalBridge` process spawning (`_launch_bridge`, `BRIDGE_PATHS`, `SEND_PORT`, `RECV_PORT`).
   - Connect directly to `Engine.get_singleton(&"DualSense")` when present (`_ds`).
   - In `_process(dt)`: call `_ds.poll()`, update `connected = _ds.is_connected(0)`, `is_bluetooth = (_ds.get_transport(0) == DualSense.TRANSPORT_BLUETOOTH)`, `bridge_running = (_ds != null)` (kept for UI/debug compatibility), `touch = _ds.get_touch_position(0)` if `_ds.is_touch_active(0)` else `null`, `accel = _ds.get_accelerometer(0)`, `shake` from `_ds.get_gyroscope(0)` jitter buffer, and `haptic_error`/`hid_status` from `_ds.get_diagnostics(0)`.
   - Keep all existing button/stick/trigger input reading via Godot's `Input` joypad + keyboard/mouse fallback (plus `touchpad` button via `_ds.is_touchpad_pressed(0)`), and preserve every public method/property `main.gd` uses (`down`, `just`, `move`, `look`, `l2`, `r2`, `key_r2`, `set_light`, `set_triggers`, `set_leds`, `set_mic_light`, `haptic`, `sound`, `cycle_route`, `reset_outputs`, `outputs`, `now`).
   - Map `set_triggers` (`off`, `feedback`, `weapon`, `vibration`, `slope`), `set_light`, `set_leds`, `set_mic_light`, `cycle_route` (`both` / `raw` / `apple` → `ROUTE_BOTH` / `ROUTE_RAW_HID` / `ROUTE_SYSTEM`), and `haptic` (`handles`/`left`/`right`/`l2`/`r2` → `LOCALITY_*`) directly onto `_ds`.
   - Call `_ds.reset(0)` on `NOTIFICATION_WM_CLOSE_REQUEST` / `NOTIFICATION_PREDELETE`.
   - `Pad.sound("tick")` remains a safe no-op (controller speaker audio is intentionally out of scope for v1, and `main.gd` already plays in-game audio).
   - Keep `Bridge/` and `App/` intact in `dualsense-defusal` (the standalone SwiftUI macOS demo app still uses them; only the Godot game's `pad.gd` drops the UDP bridge dependency!).
3. Verify `dualsense-defusal/game/tests/test_defusal.gd` and `test_lab.gd` (plus new `pad.gd` GDExtension smoke check) pass cleanly in headless Godot 4.7 with 0 `SCRIPT ERROR`s!

---

## 8. Portfolio Manifest (`.site/project.md`)
Include `.site/project.md` in `/Users/sean/sites/godot-dualsense` following `/Users/sean/sites/personal-site/docs/project-manifest.md` (tagline ≤ 90 chars, MIT license, `status: working` or omitted once shipped, no `updated`/`featured`).

---

## 9. Verification Plan
1. **Native C++ Unit Tests (`ctest`):** 100% pass across all protocol, CRC32, trigger math, input parsing, manager lifecycle, multi-controller, rumble timer, and NaN/Inf clamping tests.
2. **Universal macOS GDExtension Build:** `scripts/build.sh` produces `addons/godot_dualsense/bin/libgodot_dualsense.macos.dylib` verified as `arm64 x86_64` via `lipo -info` and ad-hoc signed.
3. **Headless Godot 4.7 Verification (`godot-dualsense/demo`):** `scripts/run_godot_tests.sh` verifies singleton registration, all bound methods/enums/signals, safe no-op behavior with no hardware, and zero `SCRIPT ERROR`/`Parse Error`/leaked instances.
4. **Consumer Migrations Verified in Headless Godot 4.7:**
   - `robot-battler`: `tools/run_tests.sh` passes all unit & integration tests with `addons/godot_dualsense/`.
   - `dualsense-defusal`: headless Godot test run on `game/tests/` passes all tests with `addons/godot_dualsense/` and zero `DefusalBridge` dependency.
5. **Cold Cross-Vendor Diff Verification Panel (`swarm-godot-dualsense`):** Unanimous PASS (`swarm verdicts --sha <HEAD>` exit 0) across required lenses (`executor`, `chaos`, `deslop`, `pentester`) before reporting done.
