# Standalone Open-Source Godot 4.7 DualSense GDExtension (`godot-dualsense`) — Design Specification (Rev 2)

- **Repository:** `/Users/sean/sites/godot-dualsense` (MIT License — root `LICENSE` to be created)
- **Godot Project & Addon Layout:** Root `project.godot` (Godot Asset Library / `godot-cpp-template` convention) with `addons/godot_dualsense/`, `demo/bench.tscn`, and `tests/godot/` resolving `res://addons/godot_dualsense/` directly with no duplicated addon tree.
- **Engine Compatibility Contract:** Built locally and in CI against pinned `godot-cpp` `godot-4.3-stable` (`fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce`) using its bundled `extension_api.json` (`compatibility_minimum = "4.3"`), forward-compatible with Godot 4.3 through 4.7+ (verified live against local Godot `4.7.stable.official`).
- **Target Platforms (v1):**
  - macOS Universal (`arm64` + `x86_64`, `CMAKE_OSX_DEPLOYMENT_TARGET=12.3`) via `GameController` + `CoreHaptics` + `IOKit` Raw HID
  - Linux (`x86_64`, `-fPIC`) via static-linked `hidapi` (`hidraw`, `HIDAPI_WITH_LIBUSB=OFF`, pinned `hidapi-0.14.0` commit `d3013f0af3f4029d82872c1a9487ea461a56dee4`)
  - Windows (`x86_64`) via static-linked `hidapi` (`hid` / `setupapi`, same pinned commit `d3013f0af3f4029d82872c1a9487ea461a56dee4`)
  - Editor / Headless / No-Hardware fallback (`NullBackend` selected automatically in editor or headless mode unless explicitly opted in; `MockBackend` compiled into C++ unit tests and only exposed to Godot under `-DDUALSENSE_ENABLE_TEST_HOOKS=ON`, strictly `OFF` in releases)
- **First-Party Consumers Migrated in Scope:**
  - `/Users/sean/sites/robot-battler` (replaces `native/dualsense_triggers` + `addons/dualsense_triggers`)
  - `/Users/sean/sites/dualsense-defusal` (replaces `DefusalBridge` localhost UDP helper in `game/scripts/pad.gd`)

*(All C++ sources, addon files, LICENSE, CI workflows, demo scenes, and tests described below are deliverables to be built under this specification.)*

---

## 1. Goals & Non-Goals

### Goals
1. Deliver a clean, zero-runtime-dependency, MIT-licensed Godot 4.3–4.7+ GDExtension exposing the full non-audio Sony DualSense (`0x054C:0x0CE6`) and DualSense Edge (`0x054C:0x0DF2`) feature set over USB and Bluetooth:
   - Adaptive triggers (`off`, `feedback`, `weapon`, `vibration`, `slope`) on L2 & R2
   - Localized haptics (`handles`, `left`, `right`, `left_trigger`, `right_trigger` via CoreHaptics on macOS; layered timed dual-motor rumble on Linux/Windows) + direct `set_rumble`
   - Lightbar RGB (`Color`), 5 player indicator LEDs (raw 5-bit mask + PS5 symmetric `0..5` helper), mic-mute LED (`off`, `on`, `pulse`)
   - Dual-finger touchpad (`finger 0` and `finger 1` in `[-1, 1]` y-up + touchpad click)
   - Motion sensors in a single canonical 3D coordinate frame (accelerometer in `g`, gyroscope in `rad/s`)
   - Battery level (`0..1` or `-1` unknown), battery charging state, connection transport (`USB`, `Bluetooth`, `Unknown`, `None`), product ID, player index, and multi-controller support
2. Isolate 100% of the DualSense HID wire protocol, IEEE CRC32, trigger math, input parsing, coordinate transforms, layered rumble/haptics arbitration, and single-owner desired-state diffing in a dependency-free C++17 core (`src/core/`) verified by native C++ unit tests on all 3 OSes without hardware.
3. Provide a single Engine singleton (`DualSense`, registered as an abstract class so `DualSense.new()` is blocked) that never crashes or leaks on teardown, never blocks Godot's main thread on HID writes, never opens hardware in the Godot Editor or headless test runs by default, always resets connected controllers immediately on `reset()` / `reset_all()` / shutdown, and emits signals strictly on Godot's main thread inside `poll()`.
4. Ship hardened GitHub Actions CI + release packaging (universal macOS `.dylib`, Linux `.so`, Windows `.dll`, `70-dualsense.rules`, `SHA256SUMS.txt`, and Asset Library zip) plus a root Godot demo bench & headless test suite.
5. Migrate both `robot-battler` and `dualsense-defusal` onto `addons/godot_dualsense/` with all tests passing.

### Non-Goals (Explicitly Out of Scope for v1)
- Controller built-in speaker audio routing or Bluetooth Opus-in-HID speaker/microphone streaming (intentionally excluded to avoid `libopus`/CoreAudio/WASAPI/PulseAudio dependencies; in `dualsense-defusal`, the optional USB controller speaker tick is intentionally removed while the game's existing in-game tick audio continues to play).
- Replacing Godot's built-in `Input` joypad stick/button mapping for standard gameplay.
- Mobile (iOS/Android) or Web/WASM exports in v1.

---

## 2. Architecture & Component Boundaries

```
┌──────────────────────────────────────────────────────────────────────────┐
│ Godot 4.3–4.7+ GDScript / C# Game Code                                   │
│   Engine singleton: DualSense   (optional Node helper: DualSensePoller)  │
└────────────────────────────────────┬─────────────────────────────────────┘
                                     │
┌────────────────────────────────────▼─────────────────────────────────────┐
│ GDExtension Binding Layer (src/godot/)                                   │
│   dualsense_singleton.h/.cpp, register_types.cpp                         │
│   - GDREGISTER_ABSTRACT_CLASS(DualSense) + Engine singleton "DualSense"  │
│   - Strict int/enum/index/float validation BEFORE entering core          │
│   - Lazy backend selection: NullBackend in Editor/Headless by default    │
│   - Emits signals only inside poll(); immediate flush on reset/shutdown  │
└────────────────────────────────────┬─────────────────────────────────────┘
                                     │
┌────────────────────────────────────▼─────────────────────────────────────┐
│ Pure C++17 Core (src/core/) — ZERO Godot / OS headers                    │
│   types.h           Validated enums, structs, NaN/Inf/duration clamps    │
│   hid_protocol.h/.cpp  Trigger encoding (0x05/0x21/0x25/0x26 + slope),   │
│                        USB 0x02 & BT 0x31+CRC32 output builders,         │
│                        USB 0x01 & BT 0x31 (78B+CRC) input parsers,       │
│                        canonical IMU transforms, LED masks               │
│   backend.h         Abstract DualSenseBackend interface + MockBackend    │
│   manager.h/.cpp    Single-owner desired state & per-feature dirty mask, │
│                     layered base_rumble + haptic_overlay arbitration,    │
│                     2s continuous HID keepalive, slot table, teardown    │
└───────────┬──────────────────────────┬───────────────────────┬───────────┘
            │                          │                       │
┌───────────▼──────────┐ ┌─────────────▼──────────┐ ┌──────────▼──────────┐
│ macOS Backend        │ │ Linux/Windows Backend  │ │ Null/Mock Backend   │
│ src/platform/        │ │ src/platform/          │ │ src/core/backend.h  │
│ macos_backend.mm     │ │ hidapi_backend.cpp     │ │ + null_backend.cpp  │
│ - GameController     │ │ - Static hidapi 0.14.0 │ │ - Editor/headless   │
│ - CoreHaptics        │ │ - Usage/interface filt │ │   safe default &    │
│ - IOKit + writer thr │ │ - BG writer thread     │ │   native unit tests │
└──────────────────────┘ └────────────────────────┘ └─────────────────────┘
```

### Key Architectural Invariants
1. **Strict header isolation:** Nothing in `src/core/` may `#include` any Godot, Apple, `hidapi`, or OS header. `dualsense_core` compiles as a standalone static library linked into both `dualsense_core_tests` and the GDExtension shared library.
2. **Single-owner desired state & dirty sync:** `DualSenseManager` is the SOLE owner of per-device desired `OutputState`, per-feature dirty bitmask (`DIRTY_LEFT_TRIGGER`, `DIRTY_RIGHT_TRIGGER`, `DIRTY_LIGHTBAR`, `DIRTY_PLAYER_LEDS`, `DIRTY_MIC_LED`, `DIRTY_RUMBLE`, `DIRTY_LIGHTBAR_INIT`), and `OutputRoute`. Backends do NOT maintain independent shadow caches that can desync. Whenever a backend signals `needs_full_sync` (e.g., late `IOHIDDevice` attachment, `set_output_route()` change, or failed write recovery), `DualSenseManager` re-marks all active desired fields dirty and replays them cleanly.
3. **Flush semantics (zero dropped resets, zero 1-frame lag):**
   - `reset(id)`, `reset_all()`, `play_haptic(...)`, and `shutdown()` dispatch **immediately** (never deferred to a future `poll()`), guaranteeing `NOTIFICATION_WM_CLOSE_REQUEST` / `NOTIFICATION_PREDELETE` resets always land.
   - Coalesced state setters (`set_trigger_*`, `set_lightbar`, `set_player_leds`, `set_mic_led`, `set_rumble`) mark dirty bits and are flushed via `flush()` (explicitly exposed) and automatically at the end of `poll()`. The optional `DualSensePoller` autoload runs `poll()` early (`process_priority = -100`) and schedules `call_deferred("flush")` so gameplay changes made in `_process()` flush on the **same frame**!
   - Raw HID writes (`IOHIDDeviceSetReport` / `hid_write`) run on a lightweight per-backend **background writer thread** with latest-state coalescing per device (bounded to 1 queued packet per device, never unbounded queue growth) so a sleeping/out-of-range Bluetooth controller never stalls Godot's main thread. On `shutdown()`, the writer enqueues final reset packets and joins with a bounded `250ms` timeout before closing handles.
4. **Strict validation before casts or indexing:**
   - Every float input passes through `sanitize_unit(double v)` (`std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0`) or `sanitize_nonneg(double v, double max_v)`.
   - **ALL durations are clamped inside `DualSenseManager` (core) for every backend** via `sanitize_nonneg(duration, 10.0)` (and `5.0` max for `play_haptic`) **before** converting to `int64_t` milliseconds — eliminating double-to-int64 overflow UB on `1e300`, `+Inf`, `-Inf`, or `NaN`.
   - The GDExtension binding layer range-checks every integer argument (`side ∈ {0, 1}`, `locality ∈ [0, 4]`, `mic_led ∈ [0, 2]`, `route ∈ [0, 2]`, `finger ∈ {0, 1}`, `device_id ∈ [0, MAX_DEVICES - 1]`, where `MAX_DEVICES = 16`) BEFORE constructing any core enum or indexing any array/table. Out-of-range values are safe no-ops returning defaults. Core protocol builders accept validated strongly typed enums only.
5. **Main-thread signals & callback memory safety:**
   - Backends never call Godot `emit_signal` or mutate manager structures from OS/CoreHaptics callbacks. OS attach/detach callbacks push POD notifications into a mutex-guarded queue drained only on `poll()`; CoreHaptics `stoppedHandler` / `resetHandler` only set `std::atomic<bool>` flags.
   - Exact `shutdown()` teardown order (verified by native `MockBackend` lifecycle test):
     1. Enqueue reset packets (triggers Off, rumble 0/0, player LEDs 0, mic LED Off, neutral lightbar) for all connected devices and join the writer thread (bounded 250ms timeout).
     2. Remove `NSNotificationCenter` observers (macOS).
     3. Set all CoreHaptics `stoppedHandler`/`resetHandler` to `nil` and stop all continuous players and engines (macOS).
     4. Unregister `IOHIDManager` callbacks (`NULL`), unschedule from main RunLoop, close `IOHIDManager`, and `CFRelease` every retained `IOHIDDeviceRef` (macOS) — or close all `hid_device*` handles and call `hid_exit()` (Linux/Windows).
     5. Destroy backend context.
6. **Deterministic slot IDs:** Connected devices receive the lowest unused non-negative `device_id` in `[0, MAX_DEVICES - 1]`. On unplug/replug of a single controller, it reclaims `0` (emitting `device_disconnected(0)` then `device_connected(0)`) with fresh dirty flags.
7. **Privacy in diagnostics & names:** Hardware serial numbers, Bluetooth MAC addresses, and raw `/dev/hidraw*` / IOKit device paths are NEVER returned by `get_device_name()`, `get_diagnostics()`, `get_backend_diagnostics()`, or logged via `push_error`/`ERR_PRINT`. `last_haptic_error` reports `NSError` domain and integer code only (never `localizedDescription`).

---

## 3. DualSense Wire Protocol & Canonical IMU Specification (`src/core/hid_protocol.*`)

### 3.1 Supported Hardware IDs
- Vendor ID: `0x054C` (Sony Interactive Entertainment)
- Product IDs: `0x0CE6` (DualSense), `0x0DF2` (DualSense Edge)

### 3.2 Trigger Effect Encoding (11-byte block)
All positions and strengths are sanitized to `[0.0, 1.0]`.
Quantization helpers:
- `zone(p) = clamp(int(round(p * 9.0)), 0, 9)` (10 discrete trigger zones `0..9`)
- `level(s) = clamp(int(round(s * 8.0)), 0, 8)` (0 = off, 1..8 = encoded strength `0..7`)

1. **Off (`mode = 0x05`):** `d[0] = 0x05`, `d[1..10] = 0`.
2. **Feedback (`mode = 0x21`):**
   - `s = level(strength)`; if `s == 0`, return `Off`.
   - For `i = zone(start)..9`: set bit `i` in `uint16_t active`, pack `(s - 1)` at bit offset `3 * i` in `uint32_t strengths`.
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
5. **Slope (`mode = 0x21` 10-zone linear ramp approximation):**
   - Sanitize `start_p = sanitize_unit(start)`, `end_p = max(start_p, sanitize_unit(end))`, `s0 = sanitize_unit(start_strength)`, `s1 = sanitize_unit(end_strength)`.
   - `from = zone(start_p)`, `to = max(from, zone(end_p))`.
   - For every zone `i` in `[from, 9]`:
     - If `i <= to`: `t = (to == from) ? 1.0 : double(i - from) / double(to - from)`; `zi = level(s0 + t * (s1 - s0))`.
     - Else (`i > to`): `zi = level(s1)` (holds end strength through zone 9, matching Apple's `setModeSlopeFeedback` continuous hold).
     - If `zi > 0`: set bit `i` in `active`, pack `(zi - 1)` at bit offset `3 * i` in `strengths`.
   - If `active == 0`, return `Off`.
   - *(Note: Raw HID 10-zone `0x21` encoding is an explicit approximation of Apple's native `setModeSlopeFeedbackWithStartPosition:endPosition:startStrength:endStrength:`, which macOS invokes natively when `GameController` routing is active.)*

### 3.3 Output Reports (Common 47-Byte Block, USB `0x02`, Bluetooth `0x31`)
`OutputPacketSpec` carries optional validated fields (`rumble`, `left_trigger`, `right_trigger`, `lightbar`, `player_leds`, `mic_led`, `clear_lightbar_boot_pulse`).
Common 47-byte block `b[0..46]`:
- If `rumble` present: `b[0] |= 0x01 | 0x02`; `b[2] = uint8_t(round(weak * 255.0))` (right/weak); `b[3] = uint8_t(round(strong * 255.0))` (left/strong).
- If `right_trigger` present: `b[0] |= 0x04`, copy 11 bytes to `b[10..20]`.
- If `left_trigger` present: `b[0] |= 0x08`, copy 11 bytes to `b[21..31]`.
- If `mic_led` present: `b[1] |= 0x01`, `b[8] = static_cast<uint8_t>(mic_led)` (validated `{0, 1, 2}`).
- If `clear_lightbar_boot_pulse` is true (sent once on raw HID connect): `b[39] |= 0x02` (`valid_flag2`: lightbar setup enable), `b[41] = 0x02` (`lightbar_setup`: disable firmware blue-pulse animation so subsequent `set_lightbar` / `set_player_leds` take effect immediately).
- If `player_leds` present: `b[1] |= 0x10`, `b[43] = (mask & 0x1F) | 0x20` (bit 5 = instant update, no fade).
- If `lightbar` present: `b[1] |= 0x04`, `b[44] = r`, `b[45] = g`, `b[46] = b`.
- PS5 symmetric player LED mask helper `player_led_mask(count)`:
  - `<=0 -> 0b00000`, `1 -> 0b00100`, `2 -> 0b01010`, `3 -> 0b10101`, `4 -> 0b11011`, `>=5 -> 0b11111`.

Transport framing:
- **USB (`48` bytes):** `[0x02] + common[0..46]`.
- **Bluetooth (`78` bytes):** `[0x31, uint8_t((seq & 0x0F) << 4), 0x10]` + `common[0..46]` + 24 zero bytes (`body[0..73]`) + 4-byte LE IEEE CRC32 (poly `0xEDB88320`, init `0xFFFFFFFF`, xorout `0xFFFFFFFF`) over `[0xA2] + body[0..73]`.

### 3.4 Input Report Decoding (USB `0x01` & Bluetooth `0x31`) & Canonical IMU Frame
**Strict Framing & Fail-Closed CRC Verification:**
- **USB `0x01`:** requires `len >= 64 && buf[0] == 0x01`; `s = buf + 1`.
- **Bluetooth `0x31`:** requires **`len >= 78`** AND `buf[0] == 0x31` AND `(buf[1] & 0x02) == 0` AND matching 4-byte LE IEEE CRC32 over `[0xA1] + buf[0..73]` against `buf[74..77]`; `s = buf + 2`.
  - Any Bluetooth `0x31` packet shorter than 78 bytes (e.g., 60-byte truncated/spoofed frame), any CRC mismatch, or any short legacy 10-byte BT `0x01` packet is **rejected** (`return false`).
  - Justification for `(buf[1] & 0x02) == 0`: verified on real DualSense hardware (`dualsense-defusal/Core/Tests/DualSenseCoreTests/CoreTests.swift:79-89`), where BT state reports carry `buf[1] = 0x01` (bit 1 clear) and BT mic-audio frames reuse report ID `0x31` with `buf[1] = 0xB2` (bit 1 set).

**Decoded Fields from `s[0..52]`:**
- **Touchpad & Mute buttons:** `touchpad_pressed = (s[9] & 0x02) != 0`, `mute_pressed = (s[9] & 0x04) != 0`.
- **Canonical 3D Coordinate Frame (identical across macOS, Linux, and Windows):**
  - Right-handed controller frame looking down at the face with USB-C/triggers away (`-Z`) and handles toward user (`+Z`): **`+X` right**, **`+Y` up** (out of touchpad), **`+Z` toward user**.
  - **`get_accelerometer()`** returns **gravity + linear acceleration in `g`**, such that a controller resting flat face-up on a desk reads **`(0, -1, 0)`** (matching Apple `GCMotion.gravity + GCMotion.userAcceleration` and `dualsense-defusal` tilt math).
    - **Raw HID transform (`hid_accel_to_canonical`):** DualSense IMU reports proper acceleration (`+8192` on `+Y` when flat face-up), so negate all three scaled axes: `(-raw_ax, -raw_ay, -raw_az) / 8192.0`.
    - **macOS `GCMotion` transform (`gcmotion_accel_to_canonical`):** Use non-deprecated macOS 11+ properties `(gravity.x + userAcceleration.x, gravity.y + userAcceleration.y, gravity.z + userAcceleration.z)` (never deprecated `GCMotion.acceleration`).
  - **`get_gyroscope()`** returns **right-handed angular velocity in `rad/s`** around `(+X, +Y, +Z)`.
    - **Raw HID transform (`hid_gyro_to_canonical`):** DualSense uncalibrated raw gyro is ±2000 deg/s (`16.0 LSB/(deg/s)`, matching SDL's `raw * 64 / 1024 = raw / 16.0` deg/s): `(raw_gx, raw_gy, raw_gz) / 16.0 * (pi / 180.0)`. At `raw = ±1440`, output is exactly `±pi / 2` rad/s (`±90 deg/s`).
    - **macOS `GCMotion` transform:** `(rotationRate.x, rotationRate.y, rotationRate.z)` in `rad/s`.
- **Touchpad fingers (`finger 0` at `s[32..35]`, `finger 1` at `s[36..39]`):**
  - `active = (s[i] & 0x80) == 0`
  - `raw_x = min(uint16_t(s[i+1]) | (uint16_t(s[i+2] & 0x0F) << 8), 1919)`
  - `raw_y = min(uint16_t(s[i+2] >> 4) | (uint16_t(s[i+3]) << 4), 1079)`
  - `x = (raw_x / 1919.0) * 2.0 - 1.0`, `y = 1.0 - (raw_y / 1079.0) * 2.0` (`[-1, 1]`, y-up).
- **Battery (`s[52]`):**
  - `raw_level = s[52] & 0x0F` (0..10), `raw_status = (s[52] >> 4) & 0x0F`
  - `0x0`: `BatteryState::Discharging`, `level = min(1.0f, (raw_level * 10 + 5) / 100.0f)`
  - `0x1`: `BatteryState::Charging`, `level = min(1.0f, (raw_level * 10 + 5) / 100.0f)`
  - `0x2`: `BatteryState::Full`, `level = 1.0f`
  - Else: `BatteryState::Unknown`, `level = -1.0f`.

### 3.5 Layered Rumble & Haptics Arbitration (`src/core/manager.*`)
`DualSenseManager` maintains TWO independent per-device rumble layers:
1. **`base_rumble`:** Driven by `set_rumble(weak, strong, duration)`. `duration <= 0` means continuous until `set_rumble(0, 0)` or `reset()`; `duration > 0` expires at `now_ms + int64_t(round(sanitize_nonneg(duration, 10.0) * 1000.0))`.
2. **`haptic_overlay`:** Driven by `play_haptic(locality, intensity, sharpness, duration)` on HID-only backends (Linux/Windows, or macOS `ROUTE_RAW_HID`). `duration <= 0` uses a 50ms transient pulse; `duration > 0` uses `sanitize_nonneg(duration, 5.0)`.
   - Locality motor mapping:
     - `LOCALITY_LEFT` / `LOCALITY_LEFT_TRIGGER` → `strong = intensity`, `weak = intensity * sharpness * 0.4`
     - `LOCALITY_RIGHT` / `LOCALITY_RIGHT_TRIGGER` → `weak = intensity`, `strong = intensity * (1.0 - sharpness) * 0.4`
     - `LOCALITY_HANDLES` → `strong = intensity * (1.0 - 0.5 * sharpness)`, `weak = intensity * (0.5 + 0.5 * sharpness)`
- **Effective HID rumble:** `effective_weak = max(base.weak, overlay.weak)`, `effective_strong = max(base.strong, overlay.strong)`. When `haptic_overlay` expires, `base_rumble` continues undisturbed!
- **Continuous HID Rumble Keepalive:** Because DualSense firmware stops raw HID rumble after ~5 seconds without refresh, `DualSenseManager::poll(now_ms)` re-marks `DIRTY_RUMBLE` every `2000ms` while effective HID rumble is non-zero.

---

## 4. OS Backends (`src/platform/`)

### 4.1 macOS Backend (`macos_backend.mm`, Objective-C++17 with ARC, `CMAKE_OSX_DEPLOYMENT_TARGET=12.3`)
Links `-framework Foundation -framework GameController -framework CoreHaptics -framework IOKit`.
- **Background Input:** `GCController.shouldMonitorBackgroundEvents` defaults to `NO` (privacy-safe) and is toggled explicitly via `DualSense.set_background_input(bool)`.
- **Safe Lifecycle & Pairing:**
  - `IOHIDManager` is opened with `kIOHIDOptionsTypeNone`, filtered explicitly to `kIOHIDVendorIDKey = 0x054C`, `kIOHIDProductIDKey ∈ {0x0CE6, 0x0DF2}`, **`kIOHIDDeviceUsagePageKey = kHIDPage_GenericDesktop (0x01)`**, and **`kIOHIDDeviceUsageKey = kHIDUsage_GD_GamePad (0x05)`** (never binds audio or vendor HID interfaces).
  - Scheduled ONLY on `CFRunLoopGetMain()` with matching & removal callbacks that push POD events into a mutex-guarded queue drained on `poll()`. Every held `IOHIDDeviceRef` is `CFRetain`ed on accept and `CFRelease`d ONLY on `poll()`/`shutdown()` after the writer thread finishes.
  - `NSNotificationCenter` observers for `GCControllerDidConnectNotification` and `GCControllerDidDisconnectNotification` record arrival order on the main thread.
  - **Pairing strategy:**
    - When `1` `GCDualSenseGamepad` and `1` `IOHIDDevice` are present, they pair unambiguously (setting `needs_full_sync = true` if the `IOHIDDevice` attached after the `GCController`).
    - When `> 1` controllers are present, pair newly arrived `GCController` and `IOHIDDevice` events by monotonic arrival-order queue; if multiple devices already existed at startup and cannot be unambiguously matched (e.g., 2 pre-existing pads with no shared public key), mark those slots `pairing_ambiguous = true` and **disable raw HID writes on ambiguous slots** so Player 1's LEDs/raw triggers can never clobber Player 2 (while `GameController` triggers/lightbar/CoreHaptics/touchpad/IMU continue to work cleanly on each `GCController`!). Surface `pairing_status` in `get_diagnostics()`.
- **Output Routing (Non-Racing Default):**
  - **`ROUTE_AUTO = 0` (Default):** Non-racing split — `GameController` drives triggers (native `setModeOff`/`Feedback`/`Weapon`/`Vibration`/`SlopeFeedback`), lightbar, and CoreHaptics; `IOKit` raw HID drives **only** `player_leds` and `mic_led` (zero race with Apple's driver!).
  - **`ROUTE_RAW_HID = 1`:** Sends triggers, lightbar, rumble, player LEDs, and mic LED exclusively via `IOKit` raw HID (useful if an app needs raw HID triggers across focus transitions).
  - **`ROUTE_BOTH = 2`:** Opt-in diagnostic mode mirroring `dualsense-defusal`'s legacy F3 route (sends triggers & lightbar to both `GameController` and raw HID).
  - Calling `set_output_route()` sets `needs_full_sync = true` on `DualSenseManager`.
- **CoreHaptics (`play_haptic` & continuous `set_rumble`):**
  - Lazily caches one `CHHapticEngine` per `(device, GCHapticsLocality)`. Engine `stoppedHandler` and `resetHandler` ONLY set `std::atomic<bool> engine_needs_restart` (checked/recovered safely on the main thread in `poll()` / before playback — never mutating containers from CoreHaptics' internal queue!).
  - One-shot `play_haptic(...)` uses transient (`duration <= 0`) or finite continuous (`duration ∈ (0, 5.0]`) players, separate from continuous rumble players.
  - Continuous `set_rumble(weak, strong, duration)` uses two dedicated **`CHHapticAdvancedPatternPlayer`** instances (`loopEnabled = YES`, 1.0s pattern) on `GCHapticsLocalityLeftHandle` (strong, sharpness `0.15`) and `GCHapticsLocalityRightHandle` (weak, sharpness `0.85`), explicitly stopped by `set_rumble(0, 0)` / timer expiry / `reset()` / `shutdown()` without disturbing one-shot `play_haptic` taps.
  - Errors record `NSError.domain` and `NSError.code` only (never `localizedDescription`).
- **Background Writer Thread:** Raw `IOHIDDeviceSetReport` calls execute on a dedicated writer thread with latest-state coalescing per device. Failed writes mark `hid_write_failed` so `DualSenseManager` retains dirty bits and re-syncs once the handle recovers.

### 4.2 Linux & Windows Backend (`hidapi_backend.cpp`)
Uses static-linked `hidapi` pinned to commit `d3013f0af3f4029d82872c1a9487ea461a56dee4` (`hidapi-0.14.0`, `BUILD_SHARED_LIBS=OFF`, `HIDAPI_WITH_LIBUSB=OFF` on Linux, `CMAKE_POSITION_INDEPENDENT_CODE=ON`).
- **Discovery & Multi-Interface Filtering:**
  - Scans `hid_enumerate(0x054C, 0x0000)` every 250ms in `poll()`, keeping only devices where `product_id ∈ {0x0CE6, 0x0DF2}` AND `(usage_page == 0x0001 && usage == 0x0005)` (with fallback `usage_page == 0 && interface_number == 3` on Linux kernels where USB `usage_page` may be 0). Deduplicates by internal path (never exposed publicly).
  - If `hid_open_path` fails with permission error (`EACCES` on Linux), records a sanitized backend diagnostic (`"hidraw permission denied; install 70-dualsense.rules (TAG+=\"uaccess\")"`) surfaced by `get_backend_diagnostics()`.
- **Unconditional Bluetooth `0x31` Activation & Lightbar Init:**
  - Determines transport from `hid_device_info::bus_type` (`HID_API_BUS_USB` vs `HID_API_BUS_BLUETOOTH`).
  - **Unconditionally on every Bluetooth connect** (never gated as a fallback!), reads feature report `0x05` into a 64-byte buffer with `buf[0] = 0x05` (treating return length as untrusted and ignoring any `< 0` / short payload safely) to switch the DualSense from 10-byte `0x01` reports into full 78-byte `0x31` input mode.
  - Sets `DIRTY_LIGHTBAR_INIT` on connect so the first output report clears the firmware blue-pulse boot animation (`common[39] |= 0x02`, `common[41] = 0x02`).
- **Non-Blocking Input & Background Writer Thread:**
  - Opens with `hid_set_nonblocking(dev, 1)`. Each `poll()` drains up to 64 pending reports into a 78-byte buffer and decodes the latest valid `0x01` (USB) or 78-byte CRC-checked `0x31` (BT) report via `src/core/hid_protocol.cpp`.
  - Output reports (USB `0x02` 48B or BT `0x31` 78B+CRC32) are sent by a dedicated background writer thread with per-device latest-state coalescing and monotonic 4-bit BT sequence counter. On `hid_read < 0` or `hid_write < 0`, closes the handle and queues a disconnect event.
- **Linux `udev` Rule (`packaging/70-dualsense.rules`):**
  - Ships a safe `TAG+="uaccess"` rule for USB (`ATTRS{idVendor}=="054c"`, `ATTRS{idProduct}=="0ce6"|"0df2"`) and Bluetooth (`KERNELS=="*054C:0CE6*"|"*054C:0DF2*"`) on `SUBSYSTEM=="hidraw"`. Never recommends `MODE="0666"`.

### 4.3 Editor, Headless, & Test Isolation
- Hardware backend initialization is **lazy** (deferred until first `poll()`, `flush()`, or output call — never at `MODULE_INITIALIZATION_LEVEL_SCENE` library load!).
- Backend selection automatically uses **`NullBackend`** (0 devices, zero OS/HID calls) when ANY of:
  1. `Engine::get_singleton()->is_editor_hint()` is true (prevents Editor from contending with F5 game runs or triggering macOS TCC prompts),
  2. `DisplayServer::get_singleton()->get_name() == "headless"` (unless env `GODOT_DUALSENSE_ALLOW_HEADLESS_HARDWARE=1`),
  3. Env `GODOT_DUALSENSE_BACKEND=null`.
- Any mock-injection test hook on the Godot singleton is compiled ONLY when `-DDUALSENSE_ENABLE_TEST_HOOKS=ON` (default `OFF`, strictly `OFF` in `release.yml`).

---

## 5. Public GDScript / GDExtension API (`DualSense` Singleton)

Registered with `GDREGISTER_ABSTRACT_CLASS(DualSense)` and `Engine::get_singleton()->register_singleton("DualSense", singleton)`.

### Enums (bound as class constants on `DualSense`)
- `TriggerSide`: `TRIGGER_LEFT = 0`, `TRIGGER_RIGHT = 1`
- `HapticLocality`: `LOCALITY_HANDLES = 0`, `LOCALITY_LEFT = 1`, `LOCALITY_RIGHT = 2`, `LOCALITY_LEFT_TRIGGER = 3`, `LOCALITY_RIGHT_TRIGGER = 4`
- `MicLedMode`: `MIC_LED_OFF = 0`, `MIC_LED_ON = 1`, `MIC_LED_PULSE = 2`
- `Transport`: `TRANSPORT_NONE = 0`, `TRANSPORT_USB = 1`, `TRANSPORT_BLUETOOTH = 2`, `TRANSPORT_UNKNOWN = 3`
- `BatteryState`: `BATTERY_UNKNOWN = 0`, `BATTERY_DISCHARGING = 1`, `BATTERY_CHARGING = 2`, `BATTERY_FULL = 3`
- `OutputRoute`: `ROUTE_AUTO = 0`, `ROUTE_RAW_HID = 1`, `ROUTE_BOTH = 2`

### Signals (emitted strictly on Godot's main thread during `poll()`)
- `device_connected(device_id: int)`
- `device_disconnected(device_id: int)`

### Methods (all `device_id: int = 0` default; safe no-ops on disconnected/invalid IDs)
*(Note: uses `is_device_connected` — never `is_connected`, avoiding collision with `Object.is_connected(signal, callable)`!)*

| Category | Signature | Notes |
|---|---|---|
| Lifecycle | `poll() -> void` | Pumps backend events, drains inputs, ticks rumble/haptic timers + 2s keepalive, flushes dirty outputs, emits connect/disconnect signals |
| Lifecycle | `flush() -> void` | Immediately flushes any dirty coalesced outputs to the writer thread |
| Discovery | `is_device_connected(device_id: int = 0) -> bool` | True if a DualSense occupies `device_id` |
| Discovery | `get_device_count() -> int` | Count of connected DualSense controllers |
| Discovery | `get_device_ids() -> PackedInt32Array` | Sorted active device IDs |
| Discovery | `get_device_name(device_id: int = 0) -> String` | Sanitized name (`"DualSense"` / `"DualSense Edge"` / vendor name; no serial/MAC/path) |
| Discovery | `get_product_id(device_id: int = 0) -> int` | `0x0CE6`, `0x0DF2`, or `0` if disconnected |
| Discovery | `get_player_index(device_id: int = 0) -> int` | OS player index (`0..3`) if reported, else `-1` |
| Discovery | `get_transport(device_id: int = 0) -> int` | `TRANSPORT_*` (`TRANSPORT_UNKNOWN` if connected via GC without IOKit transport yet) |
| Battery | `get_battery_level(device_id: int = 0) -> float` | `[0.0, 1.0]` or `-1.0` if unknown |
| Battery | `get_battery_state(device_id: int = 0) -> int` | `BATTERY_*` enum |
| Triggers | `set_trigger_off(side: int, device_id: int = 0) -> void` | Releases resistance |
| Triggers | `set_trigger_feedback(side: int, start: float, strength: float, device_id: int = 0) -> void` | Continuous resistance from `start` |
| Triggers | `set_trigger_weapon(side: int, start: float, end: float, strength: float, device_id: int = 0) -> void` | Crisp snap resistance between `start` and `end` |
| Triggers | `set_trigger_vibration(side: int, start: float, amplitude: float, frequency: float, device_id: int = 0) -> void` | Trigger motor buzz |
| Triggers | `set_trigger_slope(side: int, start: float, end: float, start_strength: float, end_strength: float, device_id: int = 0) -> void` | Ramping resistance `[start, end]`, holding `end_strength` past `end` |
| Haptics | `play_haptic(locality: int, intensity: float, sharpness: float, duration: float = 0.0, device_id: int = 0) -> void` | Dispatches immediately; CoreHaptics on macOS, layered timed rumble on Linux/Windows (`duration` clamped `[0, 5.0]`) |
| Rumble | `set_rumble(weak: float, strong: float, duration: float = 0.0, device_id: int = 0) -> void` | Layered base rumble (`duration <= 0` = continuous until cleared; positive clamped `[0, 10.0]`) |
| Lights | `set_lightbar(color: Color, device_id: int = 0) -> void` | RGB lightbar color |
| Lights | `set_player_leds(mask: int, device_id: int = 0) -> void` | 5-bit mask (`bit 0` leftmost .. `bit 4` rightmost) |
| Lights | `set_player_led_count(count: int, device_id: int = 0) -> void` | Symmetric PS5 pattern for `0..5` |
| Lights | `set_mic_led(mode: int, device_id: int = 0) -> void` | `MIC_LED_*` enum |
| Touchpad | `is_touch_active(finger: int = 0, device_id: int = 0) -> bool` | `finger` in `{0, 1}` |
| Touchpad | `get_touch_position(finger: int = 0, device_id: int = 0) -> Vector2` | `[-1, 1]` y-up; `Vector2.ZERO` when inactive |
| Touchpad | `is_touchpad_pressed(device_id: int = 0) -> bool` | Physical touchpad click |
| Motion | `get_accelerometer(device_id: int = 0) -> Vector3` | Canonical frame (`+X` right, `+Y` up, `+Z` user; flat rest ≈ `(0, -1, 0)` g) |
| Motion | `get_gyroscope(device_id: int = 0) -> Vector3` | Canonical right-hand angular velocity in `rad/s` |
| Control | `reset(device_id: int = 0) -> void` | Immediately releases triggers, stops rumble/haptics, clears LEDs, resets lightbar |
| Control | `reset_all() -> void` | Immediately resets all connected devices |
| Config | `set_background_input(enabled: bool) -> void` | Opt-in background monitoring on macOS (default `false`) |
| Config | `set_output_route(route: int, device_id: int = 0) -> void` | `ROUTE_*` enum (triggers full sync on macOS) |
| Diagnostics | `get_diagnostics(device_id: int = 0) -> Dictionary` | Sanitized per-device `{backend, transport, pairing_status, hid_status, raw_sends, haptics_played, last_haptic_error, route}` |
| Diagnostics | `get_backend_diagnostics() -> Dictionary` | Sanitized backend-level `{backend, initialized, device_count, permission_warning, error}` (works even with 0 devices!) |

### Addon & Optional Autoload (`addons/godot_dualsense/`)
- `addons/godot_dualsense/godot_dualsense.gdextension` (`compatibility_minimum = "4.3"`, mapping `macos`, `linux.x86_64`, `windows.x86_64`).
- `addons/godot_dualsense/plugin.cfg`, `plugin.gd`, and `dualsense_poller.gd` (optional EditorPlugin autoload: `process_priority = -100` calls `poll()` and `call_deferred("flush")` so changes in scene `_process()` flush same-frame!).

---

## 6. Build System, Supply-Chain Security, CI & Testing

### 6.1 CMake (`CMakeLists.txt`) & Local Build (`scripts/build.sh`)
- C++17 (`OBJCXX` on `APPLE`), `CMAKE_POSITION_INDEPENDENT_CODE=ON`, hidden symbol visibility.
- Pinned immutable commit SHAs (never floating branches or mutable tags!):
  - `godot-cpp`: `fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce` (`godot-4.3-stable`, using its bundled `extension_api.json` — zero `godot --dump-extension-api` drift between local and CI!).
  - `hidapi`: `d3013f0af3f4029d82872c1a9487ea461a56dee4` (`hidapi-0.14.0`, `BUILD_SHARED_LIBS=OFF`, `HIDAPI_WITH_LIBUSB=OFF`).
- Options:
  - `DUALSENSE_BUILD_GDEXTENSION=ON`
  - `DUALSENSE_BUILD_TESTS=ON` (standalone `dualsense_core_tests` binary runnable via `ctest` even when `DUALSENSE_BUILD_GDEXTENSION=OFF`)
  - `DUALSENSE_ENABLE_TEST_HOOKS=OFF` (strictly `OFF` by default and in `release.yml`)
- Outputs:
  - macOS (`CMAKE_OSX_ARCHITECTURES="arm64;x86_64"`, `CMAKE_OSX_DEPLOYMENT_TARGET=12.3`, `-fobjc-arc`, `-Wl,-dead_strip`): `libgodot_dualsense.macos.dylib`
  - Linux: `libgodot_dualsense.linux.x86_64.so`
  - Windows: `godot_dualsense.windows.x86_64.dll`
- `scripts/build.sh` fetches/verifies the exact pinned `godot-cpp` SHA into `third_party/godot-cpp`, builds Release + runs `ctest --output-on-failure`, copies + strips + ad-hoc codesigns `libgodot_dualsense.macos.dylib` into `addons/godot_dualsense/bin/`, and checks `lipo -info`.
- Compiled binaries (`addons/godot_dualsense/bin/*.dylib|*.so|*.dll`), `build/`, `.tmp/`, and `third_party/` are gitignored in `godot-dualsense` (distributed via GitHub Releases zips + `SHA256SUMS.txt`). Game repos (`robot-battler`, `dualsense-defusal`) vendor the built `addons/godot_dualsense/` folder locally (initially macOS universal `.dylib`, with a clear README/script note on syncing Linux/Windows binaries from GitHub Releases before exporting to those OSes).

### 6.2 GitHub Actions (`.github/workflows/ci.yml` & `release.yml`)
- Runners: **`macos-15`** (replacing retired `macos-14`), `ubuntu-latest` (installs `libudev-dev`), `windows-latest`.
- Top-level `permissions: contents: read`; `contents: write` ONLY on the release publish job triggered by `v*` tags. No `pull_request_target`.
- Every third-party action pinned to a full 40-char commit SHA.
- CI downloads Godot 4.7 Linux/macOS binary verified by SHA256 checksum to run `scripts/run_godot_tests.sh`.
- `release.yml` builds all 3 OSes (`DUALSENSE_ENABLE_TEST_HOOKS=OFF`), packages `godot-dualsense-<tag>.zip` containing `addons/godot_dualsense/`, `packaging/70-dualsense.rules`, `LICENSE`, `README.md`, generates `SHA256SUMS.txt`, and publishes both to the GitHub Release.

### 6.3 Native C++ & Headless Godot Test Suites
- **`tests/cpp/` (`dualsense_core_tests`):**
  1. IEEE CRC32 check value (`"123456789"` → `0xCBF43926`) and BT `0x31` output CRC (`0xA2` prefix).
  2. All 5 trigger encodings (`off`, `feedback`, `weapon`, `vibration`, `slope` linear ramp + hold through zone 9 + `end < start` clamping), `strength == 0` → `Off`, NaN/Inf/out-of-range sanitization.
  3. USB `0x02` (48B) & BT `0x31` (78B) output builders, `clear_lightbar_boot_pulse` (`b[39] |= 0x02`, `b[41] = 0x02`), player LED masks (`count 2 -> 0b01010 = 10`, etc.), mic LED, lightbar, rumble flags.
  4. USB `0x01` (64B) & BT `0x31` (78B) input decoders:
     - BT 60-byte truncated `0x31` rejected; BT `0x31` corrupted CRC rejected; BT `0x31` mic frame (`buf[1] & 0x02 != 0`) rejected; short 10B `0x01` rejected.
     - Gyro nominal scaling: `±1440 -> ±pi / 2` rad/s (`hid_gyro_to_canonical`), accel canonical transform (`(0, +8192, 0)` raw → `(0, -1, 0)` g, matching `gcmotion_accel_to_canonical` for `gravity=(0,-1,0), userAccel=(0,0,0)`).
     - Touchpad dual-finger coordinates & inactive bit `0x80`; battery discharging/charging/full/unknown.
  5. `DualSenseManager`: connect/disconnect event queue, lowest-unused ID reuse, multi-controller isolation, reversed discovery / ambiguous pairing skipping raw writes without cross-wiring, single-owner dirty tracking + `needs_full_sync` replay after late HID attach or route switch + dirty retention on failed write, layered `base_rumble` + `haptic_overlay` (`max` composition; overlay expiry preserves base rumble!), 2000ms continuous HID keepalive, duration clamping (`1e300`, `+Inf`, `-Inf`, `NaN`), invalid int/enum matrix (`-1`, `max+1`, `INT64_MAX`), and exact `shutdown()` teardown order via `MockBackend`.
- **`tests/godot/` + `scripts/run_godot_tests.sh`:**
  - Runs headless Godot 4.7 foreground with temp `HOME=`, hard-failing on `SCRIPT ERROR`, `Parse Error`, or zero passing checks (`godot-project-workflow`).
  - Verifies `Engine.has_singleton(&"DualSense")`, `DualSense` cannot be `.new()`-instantiated, all methods/constants/signals exist, `get_backend_diagnostics()` reports `"null"` in headless mode (no real hardware actuated!), invalid IDs/enums/NaN/Inf/INT64_MAX are safe no-ops, and Godot exits with zero leaked objects.

---

## 7. Consumer Migrations

### 7.1 `robot-battler` (`/Users/sean/sites/robot-battler`)
1. Install built `addons/godot_dualsense/` (macOS universal `.dylib`, `.gdextension`, `plugin.cfg`) and remove `addons/dualsense_triggers/` and `native/dualsense_triggers/`.
2. Update `arena/controller_feedback.gd`:
   - Resolve `_backend = Engine.get_singleton(&"DualSense")` when `Engine.has_singleton(&"DualSense")` (keeping injectable `_backend` / static `_apply_to_backend` for `FakeBackend` unit tests!).
   - Replace `ClassDB.class_exists(&"DualSenseTriggers")` with `Engine.has_singleton(&"DualSense")` in `has_trigger_backend()`, and call `_backend.call("poll")` in `_process` and `_backend.call("is_device_connected", 0)` in `_can_send_triggers()` (retaining `is_dualsense()`).
   - Map `set_trigger_off`, `set_trigger_feedback`, `set_trigger_weapon`, `set_trigger_vibration` in `_apply_to_backend`.
   - Keep `Input.start_joy_vibration` and `Input.set_joy_light` for generic pads (do NOT dual-drive lightbar via both `Input.set_joy_light` and `DualSense.set_lightbar`).
3. Update `tests/integration/test_controller_feedback.gd` for the new `DualSense` method names and add a test confirming `Engine.has_singleton(&"DualSense")` loads cleanly in Godot 4.7.
4. Update `tools/build_dualsense_ext.sh` to build & sync `addons/godot_dualsense/` from `/Users/sean/sites/godot-dualsense` (overrideable via `GODOT_DUALSENSE_DIR`).
5. Run `tools/run_tests.sh` and confirm 100% pass with 0 `SCRIPT ERROR`s.

### 7.2 `dualsense-defusal` (`/Users/sean/sites/dualsense-defusal`)
1. Install built `addons/godot_dualsense/` into `game/addons/godot_dualsense/`.
2. Refactor `game/scripts/pad.gd`:
   - Remove UDP sockets (`_out`, `_in`, `SEND_PORT`, `RECV_PORT`) and `DefusalBridge` process spawning (`_launch_bridge`, `BRIDGE_PATHS`).
   - Resolve `_ds = Engine.get_singleton(&"DualSense") if Engine.has_singleton(&"DualSense") else null`.
   - **Parse-safe fallback (zero bare `DualSense.*` identifiers):** Mirror integer constants locally (`_TRANSPORT_BT := 2`, `_ROUTE_MAP`, `_LOCALITY_MAP`) so `pad.gd` parses and falls back to keyboard/mouse/generic gamepad cleanly even on platforms where the native binary is absent!
   - **Complete button mapping:** Add the 4 bridge-only buttons to `JOY`: `"create": JOY_BUTTON_BACK`, `"l3": JOY_BUTTON_LEFT_STICK`, `"r3": JOY_BUTTON_RIGHT_STICK`, `"ps": JOY_BUTTON_GUIDE` (keeping `touchpad` via both `JOY_BUTTON_TOUCHPAD` and `_ds.is_touchpad_pressed(0)`).
   - Preserve EVERY public property and method consumed by `main.gd`: `connected`, `is_bluetooth`, `bridge_running` (`_ds != null`), `touch`, `accel`, `shake`, `haptic_error`, `recent_haptics`, `mouse_delta`, `skip_title`, `route`, `hid_status`, `now()`, `outputs()`, `down()`, `just()`, `move()`, `look()`, `l2()`, `r2()`, `key_r2()`, `trigger_off()`, `trigger_feedback()`, `trigger_weapon()`, `trigger_vibration()`, `trigger_slope()`, `cycle_route()`, `reset_outputs()`, `set_light()`, `set_triggers()`, `set_leds()` (passing count 0..5 -> LED mask `LED_MASKS[count]` once via `set_player_leds`), `set_mic_light()`, `haptic()`, and `sound()` (documented intentional no-op since USB controller speaker tick is removed while `main.gd` plays local tick audio).
   - Call `_ds.poll()` early (`process_priority = -100`), `_ds.flush()` after applying dirty outputs, and `_ds.reset(0)` immediately on `NOTIFICATION_WM_CLOSE_REQUEST` / `NOTIFICATION_PREDELETE`.
   - Leave `Bridge/` and `App/` intact (note: `Bridge` consumes `App` sources per `project.yml`, while the SwiftUI `App` target is independent of `Bridge`).
3. Add a headless Godot test in `game/tests/test_pad.gd` covering `Pad` loading with `DualSense`, Create + D-pad input without UDP, `set_leds(2)` → mask `10` sent once, trigger/route/haptic translation, and parse-safe degradation; run `test_defusal.gd`, `test_lab.gd`, and `test_pad.gd` in headless Godot 4.7 with 0 `SCRIPT ERROR`s.

---

## 8. Portfolio Manifest (`.site/project.md`)
Create `/Users/sean/sites/godot-dualsense/.site/project.md` following `/Users/sean/sites/personal-site/docs/project-manifest.md` (tagline ≤ 90 chars, MIT license, `status: working` or omitted on ship, no `updated`/`featured`).

---

## 9. Verification Plan
1. `ctest --output-on-failure`: 100% pass on all `dualsense_core_tests` (protocol, CRC32, triggers, input parsing, canonical IMU, layered rumble, duration clamping, invalid enum matrix, multi-controller/ambiguous pairing, teardown order).
2. `scripts/build.sh`: compiles universal `arm64 + x86_64` macOS `libgodot_dualsense.macos.dylib` against pinned `godot-cpp` `godot-4.3-stable`, strips & ad-hoc signs, verifies with `lipo -info`.
3. `scripts/run_godot_tests.sh`: headless Godot 4.7 loads `DualSense`, verifies all bindings/constants/safety/headless isolation, exits cleanly with 0 `SCRIPT ERROR` / `Parse Error` / leaked instances.
4. Consumer verification in headless Godot 4.7: `robot-battler/tools/run_tests.sh` passes 100%; `dualsense-defusal/game/tests/{test_defusal,test_lab,test_pad}.gd` pass 100%.
5. Cold cross-vendor diff verification panel (`swarm-godot-dualsense`): unanimous PASS (`swarm verdicts --sha <HEAD>` exit 0).
