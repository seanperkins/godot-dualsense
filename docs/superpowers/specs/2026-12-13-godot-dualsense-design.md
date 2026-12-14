# Standalone Open-Source Godot 4.7 DualSense GDExtension (`godot-dualsense`) — Design Specification (Rev 5)

- **Repository:** `/Users/sean/sites/godot-dualsense` (MIT License — root `LICENSE` to be created)
- **Godot Project & Addon Layout:** Root `project.godot` (Godot Asset Library / `godot-cpp-template` convention) with `addons/godot_dualsense/`, `demo/bench.tscn`, and `tests/godot/` resolving `res://addons/godot_dualsense/` directly with no duplicated addon tree.
- **Engine Compatibility Contract:** Built locally and in CI against pinned `godot-cpp` `refs/tags/godot-4.3-stable` (`fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce`) using its bundled `extension_api.json` (`compatibility_minimum = "4.3"`), forward-compatible with Godot 4.3 through 4.7+ (live loading and test verification planned against local Godot `4.7.stable.official.5b4e0cb0f`).
- **Target Platforms (v1):**
  - macOS Universal (`arm64` + `x86_64`, `CMAKE_OSX_DEPLOYMENT_TARGET=12.3`) via `GameController` + `CoreHaptics` + `IOKit` Raw HID
  - Linux (`x86_64`, `-fPIC`) via static-linked `hidapi` (`hidraw`, `HIDAPI_WITH_LIBUSB=OFF`, pinned `refs/tags/hidapi-0.14.0^{}` commit `d3013f0af3f4029d82872c1a9487ea461a56dee4`)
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
   - Dual-finger touchpad (`finger 0` and `finger 1` in `[-1, 1]` y-up + touchpad click) and mute button state (`is_mute_pressed`)
   - Motion sensors in a single canonical 3D coordinate frame (accelerometer in `g`, gyroscope in `rad/s`)
   - Battery level (`0..1` or `-1` unknown), battery charging state, connection transport (`USB`, `Bluetooth`, `Unknown`, `None`), product ID, player index, and multi-controller support
2. Isolate 100% of the DualSense HID wire protocol, IEEE CRC32, trigger math, input parsing, coordinate transforms, layered rumble/haptics arbitration, and single-owner desired-state diffing in a dependency-free C++17 core (`src/core/`) verified by native C++ unit tests on all 3 OSes without hardware.
3. Provide a single Engine singleton (`DualSense`, registered as an abstract class so `DualSense.new()` is blocked) that never crashes, UAFs, or leaks on teardown, never blocks Godot's main thread on HID writes, never opens hardware in the Godot Editor or headless test runs by default, always dispatches best-effort reset packets immediately on `reset()` / `reset_all()` / shutdown, and emits signals strictly on Godot's main thread inside `poll()`.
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
│                     route-gated 2s HID keepalive, slot table, teardown   │
└───────────┬──────────────────────────┬───────────────────────┬───────────┘
            │                          │                       │
┌───────────▼──────────┐ ┌─────────────▼──────────┐ ┌──────────▼──────────┐
│ macOS Backend        │ │ Linux/Windows Backend  │ │ Null/Mock Backend   │
│ src/platform/        │ │ src/platform/          │ │ src/core/backend.h  │
│ macos_backend.mm     │ │ hidapi_backend.cpp     │ │ + null_backend.cpp  │
│ - GameController     │ │ - Static hidapi 0.14.0 │ │ - Editor/headless   │
│ - CoreHaptics        │ │ - Usage/interface filt │ │   safe default &    │
│ - IOKit + writer thr │ │ - Per-dev I/O thread   │ │   native unit tests │
└──────────────────────┘ └────────────────────────┘ └─────────────────────┘
```

### Key Architectural Invariants
1. **Strict header isolation:** Nothing in `src/core/` may `#include` any Godot, Apple, `hidapi`, or OS header. `dualsense_core` compiles as a standalone static library linked into both `dualsense_core_tests` and the GDExtension shared library.
2. **Single-owner desired state, structured coalescing & dirty sync:**
   - `DualSenseManager` is the SOLE owner of per-device desired `OutputState`, per-feature dirty bitmask (`DIRTY_LEFT_TRIGGER`, `DIRTY_RIGHT_TRIGGER`, `DIRTY_LIGHTBAR`, `DIRTY_PLAYER_LEDS`, `DIRTY_MIC_LED`, `DIRTY_RUMBLE`), and `OutputRoute`.
   - Backends NEVER coalesce raw serialized byte buffers (which would drop orthogonal dirty fields between back-to-back flushes!) and NEVER do wholesale `pending_state = incoming_state` overwrites (which would clobber an already-queued `on_route_changing()` rumble clear!). Instead, each per-device pending slot merges strictly **per dirty bit**: `if (incoming_dirty & DIRTY_X) pending_state.x = incoming_state.x;` followed by `pending_dirty |= incoming_dirty;` (plus a separate `bool pending_lightbar_init` sent as its own standalone report first). The writer thread builds wire bytes (and increments the 4-bit BT sequence counter) right before the OS write syscall.
   - Whenever a backend signals `needs_full_sync` (late `IOHIDDevice` attach, `set_output_route()` change, or failed write recovery), `DualSenseManager` re-marks all active desired fields dirty and replays them cleanly. `lightbar_init_done` is marked true ONLY after the standalone lightbar-init write succeeds.
3. **Flush semantics & lazy-init guard:**
   - `reset(id)`, `reset_all()`, `play_haptic(...)`, and `shutdown()` dispatch **immediately** (never deferred to a future `poll()`), guaranteeing `NOTIFICATION_WM_CLOSE_REQUEST` / `NOTIFICATION_PREDELETE` resets always enqueue immediately.
   - `reset()`, `reset_all()`, `flush()`, and `shutdown()` are **no-ops when the backend has not been lazily initialized yet**, so quitting from a menu or test never spins up hardware handles just to tear them down.
   - Coalesced state setters (`set_trigger_*`, `set_lightbar`, `set_player_leds`, `set_mic_led`, `set_rumble`) mark dirty bits and are flushed via `flush()` (explicitly exposed) and automatically at the end of `poll()`. `DualSensePoller` runs `poll()` early (`process_priority = -100`) and calls `call_deferred("_flush")` so scene `_process()` updates flush on the **same frame**.
4. **Strict validation before casts or indexing:**
   - Every float input passes through `sanitize_unit(double v)` (`std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : 0.0`) or `sanitize_nonneg(double v, double max_v)`.
   - **ALL durations are clamped inside `DualSenseManager` (core) for every backend** via `sanitize_nonneg(duration, 10.0)` (`5.0` max for `play_haptic`) **before** converting to `int64_t` milliseconds — eliminating double-to-int64 overflow UB on `1e300`, `+Inf`, `-Inf`, or `NaN`.
   - The GDExtension binding layer range-checks every integer argument (`side ∈ {0, 1}`, `locality ∈ [0, 4]`, `mic_led ∈ [0, 2]`, `route ∈ [0, 2]`, `finger ∈ {0, 1}`, `device_id ∈ [0, MAX_DEVICES - 1]`, where `MAX_DEVICES = 16`) BEFORE constructing any core enum or indexing any array/table. Out-of-range values are safe no-ops returning defaults. Core protocol builders accept validated strongly typed enums only.
5. **Cross-thread handle ownership & timeout-safe `shutdown()` (zero UAF, zero `std::terminate`):**
   - **Exclusive handle ownership:**
     - On `hidapi` (Linux/Windows): each connected device has a dedicated per-device worker thread owning a `std::shared_ptr<HidDeviceWorker>`. Once opened on the main thread, that worker thread **exclusively owns** the `hid_device*` for `hid_read`, `hid_write`, `hid_error`, and `hid_close` (in the worker's cleanup / handle destructor). Main-thread `poll()` NEVER touches `hid_device*`; it only reads latest decoded `InputState` snapshots and error/disconnect flags from a mutex-guarded mailbox.
     - On macOS (`IOKit`): `IOHIDManagerRef` is wrapped in `std::shared_ptr<IOHidManagerHolder>` (destructor calls `IOHIDManagerClose` + `CFRelease(manager)` exactly once) and every held `IOHIDDeviceRef` is wrapped in `std::shared_ptr<IOHidHandle>` (`CFRetain` on wrap, `CFRelease` on destruction). The background HID writer thread holds a `std::shared_ptr<MacWriterState>` (which also holds a copy of `std::shared_ptr<IOHidManagerHolder>`) and copies the `std::shared_ptr<IOHidHandle>` while invoking `IOHIDDeviceSetReport`. The writer NEVER closes handles or touches manager state; it only sets atomic failure flags. Main-thread `poll()` drops its device reference on disconnect, so `CFRelease` executes strictly after any in-flight write finishes.
   - **Module pinning & `reloadable = false` (prevents unloaded-code SIGSEGV on detach):** Because Godot's `GDExtension::close_library` invokes `dlclose` / `FreeLibrary` after `uninitialize_module`, `pin_current_module()` pins the extension binary at init and returns `bool module_pinned` (Linux: linked with `-Wl,-z,nodelete` so ELF `DF_1_NODELETE` guarantees `module_pinned = true`, verified in CI via `readelf -d … | grep -q NODELETE`; Windows: `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, ...) != 0`; macOS: `dladdr(...) != 0 && dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NODELETE) != nullptr`), and `godot_dualsense.gdextension` sets `reloadable = false`. **`detach()` on shutdown timeout is permitted ONLY when `module_pinned == true`; if `module_pinned == false`, `shutdown()` falls back to blocking `join()`** so a worker thread can never outlive an unpinned library mapping. After detach, workers touch zero static/global library state (no function-local statics, no global logger, no `hidapi` globals) — all worker state lives strictly inside the worker's `std::shared_ptr`.
   - **Exact 6-step `shutdown()` order (best-effort reset, single shared 250ms budget, UAF-proof & leak-free cleanup):**
     1. Enqueue best-effort final reset packets (triggers Off, rumble 0/0, player LEDs 0, mic LED Off, neutral lightbar) for all connected devices, set worker `stop_requested = true`, and notify condition variables. Workers observing `stop_requested == true` immediately skip `hid_read_timeout`, drain any remaining `pending_dirty != 0` (the final reset packet!) one last time, and signal `exited`.
     2. Wait against a **single shared deadline** (`steady_clock::now() + 250ms` across all workers combined) for each worker's `exited` condition variable. For each worker that exits before the deadline: `join()` cleanly. For any worker still blocked inside an OS syscall (e.g., Windows `hid_write` up to 1000ms or sleeping BT `IOHIDDeviceSetReport`) at the deadline: if `module_pinned == true`, **`detach()`** it cleanly (the detached thread retains its `std::shared_ptr` — including `IOHidManagerHolder` on macOS — so its destructor closes and releases the handle/manager **exactly once** when the syscall returns); if `module_pinned == false`, perform a blocking `join()`.
     3. Remove `NSNotificationCenter` observers (macOS).
     4. Set all CoreHaptics `stoppedHandler`/`resetHandler` to `nil` and stop all continuous players and engines (macOS).
     5. Unregister `IOHIDManager` callbacks (`NULL`), unschedule `IOHIDManager` from the main RunLoop, and drop the main thread's `std::shared_ptr<IOHidManagerHolder>` (macOS — closing and releasing immediately if the writer already joined, or automatically when the detached writer's `std::shared_ptr` drops after its final write returns). On `hidapi`, **only if all workers joined cleanly**, call `hid_exit()` (if any `hidapi` worker was detached, process-lifetime retention of `hidapi` global state is an explicit intentional exception so the detached thread does not race with `hid_exit()`).
     6. Destroy backend shell (any detached worker owns its own `std::shared_ptr` state independently).
6. **Main-thread signals & deterministic slot IDs:**
   - Backends never call Godot `emit_signal` from OS/worker callbacks. Connect/disconnect events queue into a mutex-guarded vector drained strictly inside `poll()`.
   - Connected devices receive the lowest unused non-negative `device_id` in `[0, MAX_DEVICES - 1]`. On unplug/replug of a single controller, it reclaims `0` with fresh dirty flags.
7. **Privacy in diagnostics & names:** Hardware serial numbers, Bluetooth MAC addresses, and raw `/dev/hidraw*` / IOKit device paths are NEVER returned by `get_device_name()`, `get_diagnostics()`, `get_backend_diagnostics()`, or logged. `last_haptic_error` reports `NSError` domain and integer code only (never `localizedDescription`).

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

Range normalization helper for strict-order effects (`Weapon`, `Slope`) required by Apple's `GCDualSenseAdaptiveTrigger.h` (`float` `endPosition > startPosition`):
- `normalize_range(start, end) -> {float s, float e}`: narrow after clamping (`float s = static_cast<float>(sanitize_unit(start))`, `float e = static_cast<float>(sanitize_unit(end))`); if `e - s < 1e-3f`, clamp `s = std::min(s, 0.95f)` and set `e = std::min(1.0f, s + 0.05f)` — guarantees strict `e > s` in IEEE `float32` (preventing `(0.5, 0.500000001)` or `(0.99999999, 1.0)` from collapsing to equal floats!) before both native `GameController` and raw HID encoding.

1. **Off (`mode = 0x05`):** `d[0] = 0x05`, `d[1..10] = 0`.
2. **Feedback (`mode = 0x21`):**
   - `s = level(strength)`; if `s == 0`, return `Off`.
   - For `i = zone(start)..9`: set bit `i` in `uint16_t active`, pack `(s - 1)` at bit offset `3 * i` in `uint32_t strengths`.
   - `d[0] = 0x21`, `d[1..2] = active` (LE), `d[3..6] = strengths` (LE), `d[7..10] = 0`.
3. **Weapon (`mode = 0x25`):**
   - `s = level(strength)`; if `s == 0`, return `Off`.
   - `[start_p, end_p] = normalize_range(start, end)`.
   - `from = clamp(zone(start_p), 2, 7)`
   - `to = clamp(zone(end_p), from + 1, 8)`
   - `zones = uint16_t((1u << from) | (1u << to))`
   - `d[0] = 0x25`, `d[1..2] = zones` (LE), `d[3] = uint8_t(s - 1)`, `d[4..10] = 0`.
4. **Vibration (`mode = 0x26`):**
   - `s = level(amplitude)`; if `s == 0`, return `Off`.
   - Pack `active` (`d[1..2]`) and `strengths` (`d[3..6]`) identically to `Feedback` with `d[0] = 0x26`.
   - `d[9] = uint8_t(clamp(int(round(sanitize_unit(frequency) * 255.0)), 1, 255))`.
5. **Slope (`mode = 0x21` 10-zone linear ramp approximation, ending at `end`):**
   - `[start_p, end_p] = normalize_range(start, end)`, `s0 = sanitize_unit(start_strength)`, `s1 = sanitize_unit(end_strength)`.
   - `from = zone(start_p)`, `to = max(from, zone(end_p))`.
   - For each zone `i` in `[from, to]` ONLY (zones `> to` remain `0`, matching Apple's `GCDualSenseAdaptiveTrigger.h:99-107` where slope resistance ends beyond `endPosition`!):
     - `t = (to == from) ? 1.0 : double(i - from) / double(to - from)`
     - `zi = level(s0 + t * (s1 - s0))`
     - If `zi > 0`: set bit `i` in `active`, pack `(zi - 1)` at bit offset `3 * i` in `strengths`.
   - If `active == 0`, return `Off`.
   - *(Note: Raw HID 10-zone `0x21` encoding is an explicit approximation of Apple's native `setModeSlopeFeedbackWithStartPosition:endPosition:startStrength:endStrength:`, invoked natively on macOS when `GameController` routing is active.)*

### 3.3 Output Reports (Common 47-Byte Block, USB `0x02`, Bluetooth `0x31`)
`OutputPacketSpec` carries optional validated fields (`rumble`, `left_trigger`, `right_trigger`, `lightbar`, `player_leds`, `mic_led`).
Common 47-byte block `b[0..46]`:
- If `rumble` present: `b[0] |= 0x01 | 0x02`; `b[2] = uint8_t(round(weak * 255.0))` (right/weak); `b[3] = uint8_t(round(strong * 255.0))` (left/strong).
- If `right_trigger` present: `b[0] |= 0x04`, copy 11 bytes to `b[10..20]`.
- If `left_trigger` present: `b[0] |= 0x08`, copy 11 bytes to `b[21..31]`.
- If `mic_led` present: `b[1] |= 0x01`, `b[8] = static_cast<uint8_t>(mic_led)` (validated `{0, 1, 2}`).
- If `player_leds` present: `b[1] |= 0x10`, `b[43] = (mask & 0x1F) | 0x20` (bit 5 = instant update, no fade).
- If `lightbar` present: `b[1] |= 0x04`, `b[44] = r`, `b[45] = g`, `b[46] = b`.
- **Standalone Lightbar Boot-Pulse Clear (`build_lightbar_init_common()`):** Builds a standalone 47-byte common block with ONLY `b[39] = 0x02` (`valid_flag2`: lightbar setup enable) and `b[41] = 0x02` (`LIGHTBAR_SETUP_LIGHT_OUT`) — **never combined with `b[1] |= 0x04` (RGB)** in the same packet (on DualSense firmware, setting `LIGHT_OUT` alongside RGB triggers fade-out and blanks the RGB color!). Sent ONCE before any RGB packet strictly when raw HID owns the lightbar (`hidapi` on Linux/Windows, and macOS only when entering `ROUTE_RAW_HID` without prior init — never on macOS `ROUTE_AUTO`).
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
  - Note on `(buf[1] & 0x02) == 0`: in `dualsense-defusal/Core/Tests/DualSenseCoreTests/CoreTests.swift:79-89`, real hardware BT mic frames carry prefix `[0x31, 0xB2, ...]` (bit 1 set), while standard BT state reports have bit 1 clear (tested via synthetic state fixtures).

**Decoded Fields from `s[0..52]`:**
- **Touchpad & Mute buttons:** `touchpad_pressed = (s[9] & 0x02) != 0`, `mute_pressed = (s[9] & 0x04) != 0`.
- **Gyroscope raw bytes:** 3 little-endian `int16_t` at **`s[15..16]` (X), `s[17..18]` (Y), `s[19..20]` (Z)**.
- **Accelerometer raw bytes:** 3 little-endian `int16_t` at **`s[21..22]` (X), `s[23..24]` (Y), `s[25..26]` (Z)**.
- **Canonical 3D Coordinate Frame (identical across macOS, Linux, and Windows):**
  - Right-handed controller frame looking down at the face with USB-C/triggers away (`-Z`) and handles toward user (`+Z`): **`+X` right**, **`+Y` up** (out of touchpad), **`+Z` toward user**.
  - **`get_accelerometer()`** returns **gravity + linear acceleration in `g`**, such that a controller resting flat face-up on a desk reads **`(0, -1, 0)`**:
    - **Raw HID transform (`hid_accel_to_canonical`):** DualSense IMU reports proper acceleration (`+8192` on `+Y` when flat face-up), so negate all three scaled axes: `(-raw_ax, -raw_ay, -raw_az) / 8192.0`.
    - **macOS `GCMotion` transform (`gcmotion_accel_to_canonical`):** Check `motion.hasGravityAndUserAcceleration` (per `GCMotion.h:135-142`): when `YES`, return `(gravity.x + userAcceleration.x, gravity.y + userAcceleration.y, gravity.z + userAcceleration.z)`; when `NO`, return `motion.acceleration` (total acceleration, available macOS 11+).
  - **`get_gyroscope()`** returns **right-handed angular velocity in `rad/s`** around `(+X, +Y, +Z)`:
    - **Raw HID transform (`hid_gyro_to_canonical`):** DualSense uncalibrated raw gyro is ±2000 deg/s (`16.0 LSB/(deg/s)`, matching `SDL_hidapi_ps5.c`'s `raw * 64 / 1024 = raw / 16.0` deg/s): `(raw_gx, raw_gy, raw_gz) / 16.0 * (pi / 180.0)`. At `raw = ±1440`, output is exactly `±pi / 2` rad/s.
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

### 3.5 Layered Rumble, Haptics Arbitration & Route Boundary (`src/core/manager.*`)
`DualSenseBackend` exposes three narrow route/capability hooks:
- `bool uses_hid_rumble(int device_id, OutputRoute route) const` — gates the `2000ms` continuous `DIRTY_RUMBLE` keepalive in `DualSenseManager` (`false` on macOS `ROUTE_AUTO`/`ROUTE_BOTH` where looping CoreHaptics players run; `true` on Linux/Windows and macOS `ROUTE_RAW_HID`).
- `bool play_native_haptic(int device_id, HapticLocality loc, double intensity, double sharpness, double duration)` — returns `true` when macOS CoreHaptics plays the event natively; returns `false` (on Linux/Windows or macOS `ROUTE_RAW_HID`) to activate `DualSenseManager`'s `haptic_overlay` layer.
- `void on_route_changing(int device_id, OutputRoute old_route, OutputRoute new_route)` — called BEFORE `needs_full_sync` replay so the outgoing transport's rumble is quiesced (stops looping CoreHaptics players when leaving GC rumble; enqueues raw HID `(0, 0)` rumble clear when leaving raw HID rumble).

`DualSenseManager` maintains TWO independent per-device rumble layers:
1. **`base_rumble`:** Driven by `set_rumble(weak, strong, duration)`. `duration <= 0` means continuous until `set_rumble(0, 0)` or `reset()`; `duration > 0` expires at `now_ms + int64_t(round(sanitize_nonneg(duration, 10.0) * 1000.0))`.
2. **`haptic_overlay`:** Driven by `play_haptic(...)` whenever `play_native_haptic` returns `false`. `duration <= 0` uses a 50ms transient pulse; `duration > 0` uses `sanitize_nonneg(duration, 5.0)`.
   - Locality motor mapping:
     - `LOCALITY_LEFT` / `LOCALITY_LEFT_TRIGGER` → `strong = intensity`, `weak = intensity * sharpness * 0.4`
     - `LOCALITY_RIGHT` / `LOCALITY_RIGHT_TRIGGER` → `weak = intensity`, `strong = intensity * (1.0 - sharpness) * 0.4`
     - `LOCALITY_HANDLES` → `strong = intensity * (1.0 - 0.5 * sharpness)`, `weak = intensity * (0.5 + 0.5 * sharpness)`
- **Effective HID rumble:** `effective_weak = max(base.weak, overlay.weak)`, `effective_strong = max(base.strong, overlay.strong)`. When `haptic_overlay` expires, `base_rumble` continues undisturbed!
- **Route-gated Keepalive:** While `uses_hid_rumble(id, route)` is true and effective HID rumble is non-zero, `DualSenseManager::poll(now_ms)` re-marks `DIRTY_RUMBLE` every `2000ms` so DualSense firmware does not auto-stop continuous HID rumble at ~5s.

---

## 4. OS Backends (`src/platform/`)

### 4.1 macOS Backend (`macos_backend.mm`, Objective-C++17 with ARC, `CMAKE_OSX_DEPLOYMENT_TARGET=12.3`)
Links `-framework Foundation -framework GameController -framework CoreHaptics -framework IOKit`.
- **Background Input:** `GCController.shouldMonitorBackgroundEvents` defaults to `NO` and is toggled explicitly via `DualSense.set_background_input(bool)`.
- **Input Reading (zero Input Monitoring TCC prompt):** Touchpad (`touchpadPrimary`, `touchpadSecondary`, `touchpadButton`), motion (`GCMotion`), and battery (`GCDeviceBattery`) are read **strictly via `GameController`** — the backend never calls `IOHIDDeviceRegisterInputReportCallback`. On attach, if `controller.motion.sensorsRequireManualActivation == YES`, immediately set `controller.motion.sensorsActive = YES` (per `GCMotion.h:121-132`). `is_mute_pressed()` returns `false` on macOS (not exposed by `GCDualSenseGamepad`).
- **Safe Lifecycle & Pairing:**
  - `IOHIDManager` is opened with `kIOHIDOptionsTypeNone`, filtered explicitly to `kIOHIDVendorIDKey = 0x054C`, `kIOHIDProductIDKey ∈ {0x0CE6, 0x0DF2}`, `kIOHIDDeviceUsagePageKey = kHIDPage_GenericDesktop (0x01)`, and `kIOHIDDeviceUsageKey = kHIDUsage_GD_GamePad (0x05)`.
  - Scheduled ONLY on `CFRunLoopGetMain()` with matching & removal callbacks pushing POD events into a mutex-guarded queue drained on `poll()`. Every held `IOHIDDeviceRef` is wrapped in `std::shared_ptr<IOHidHandle>` (`CFRetain`/`CFRelease`).
  - **Strict Pairing Policy (no cross-wiring under startup OR hotplug reversed discovery):** Because public `GCController` exposes no hardware serial/registry key matching `IOHIDDevice`, raw HID pairing is enabled ONLY when there is a single unambiguous pair (`1` `GCDualSenseGamepad` and `1` `IOHIDDevice` attached). Whenever `> 1` DualSense controllers are connected (whether at startup or hotplug, including reversed `GC A,B` vs `HID B,A`), mark those slots `pairing_status = "ambiguous"` and **disable raw HID writes** on all ambiguous slots (`GameController` triggers, lightbar, CoreHaptics, touchpad, IMU, and battery continue working cleanly per controller!). Surface `pairing_status` in `get_diagnostics()`.
- **Output Routing Matrix:**
  | Feature | `ROUTE_AUTO` (Default) | `ROUTE_RAW_HID` | `ROUTE_BOTH` (Diagnostic) |
  |---|---|---|---|
  | Adaptive Triggers | `GameController` (native) | `IOKit` raw HID | Both `GameController` + raw HID |
  | Lightbar | `GameController` | `IOKit` raw HID (standalone boot-pulse clear first) | Both `GameController` + raw HID |
  | Player LEDs & Mic LED | `IOKit` raw HID | `IOKit` raw HID | `IOKit` raw HID |
  | `play_haptic` | `CoreHaptics` | `DualSenseManager` `haptic_overlay` (raw HID) | `CoreHaptics` |
  | `set_rumble` | `CoreHaptics` looping players | `IOKit` raw HID (with 2s keepalive) | `CoreHaptics` looping players |
  - Route transitions invoke `on_route_changing()` first (stopping looping CoreHaptics players when leaving GC rumble; sending raw `(0, 0)` rumble when leaving `ROUTE_RAW_HID`) before setting `needs_full_sync = true`.
- **CoreHaptics (`play_haptic` & continuous `set_rumble`):**
  - Lazily caches one `CHHapticEngine` per `(device, GCHapticsLocality)`. Engine `stoppedHandler` and `resetHandler` ONLY set `std::atomic<bool> engine_needs_restart` (recovered safely on the main thread).
  - One-shot `play_haptic(...)` uses transient (`duration <= 0`) or finite continuous (`duration ∈ (0, 5.0]`) players, separate from continuous rumble players.
  - Continuous `set_rumble(weak, strong, duration)` uses two dedicated `CHHapticAdvancedPatternPlayer` instances (`loopEnabled = YES`, 1.0s pattern) on `GCHapticsLocalityLeftHandle` (strong, sharpness `0.15`) and `GCHapticsLocalityRightHandle` (weak, sharpness `0.85`), no-oping when `(weak, strong)` is unchanged and engine is healthy, and explicitly stopped by `set_rumble(0, 0)` / timer expiry / `on_route_changing` / `reset()` / `shutdown()`.
  - Errors record `NSError.domain` and `NSError.code` only (never `localizedDescription`).

### 4.2 Linux & Windows Backend (`hidapi_backend.cpp`)
Uses static-linked `hidapi` pinned to commit `d3013f0af3f4029d82872c1a9487ea461a56dee4` (`refs/tags/hidapi-0.14.0^{}`, `BUILD_SHARED_LIBS=OFF`, `HIDAPI_WITH_LIBUSB=OFF` on Linux, `CMAKE_POSITION_INDEPENDENT_CODE=ON`).
- **Discovery & Multi-Interface Filtering (Main Thread):**
  - Scans `hid_enumerate(0x054C, 0x0000)` every 250ms in `poll()`, keeping only devices where `product_id ∈ {0x0CE6, 0x0DF2}` AND `(usage_page == 0x0001 && usage == 0x0005)` (with Linux fallback `usage_page == 0 && interface_number == 3`). Deduplicates by internal path (never exposed publicly).
  - If `hid_open_path` fails with permission error (`EACCES` on Linux), records a sanitized backend diagnostic (`"hidraw permission denied; install 70-dualsense.rules (TAG+=\"uaccess\")"`) surfaced by `get_backend_diagnostics()`.
- **Per-Device Dedicated I/O Worker Thread (Exclusive `hid_device*` Ownership):**
  - Upon `hid_open_path` success on the main thread, ownership of `hid_device*` is transferred into a `std::shared_ptr<HidDeviceWorker>` and a per-device worker thread is spawned. All subsequent `hid_get_feature_report`, `hid_read_timeout`, `hid_write`, `hid_error`, and `hid_close` calls for that device run **exclusively** on that single worker thread!
  - **Unconditional Bluetooth `0x31` Activation:** On Bluetooth (`bus_type == HID_API_BUS_BLUETOOTH`), the worker immediately calls `hid_get_feature_report` with a 64-byte buffer (`buf[0] = 0x05`), treating the return length as untrusted, to switch the DualSense into full 78-byte `0x31` input mode.
  - **Standalone Lightbar Boot-Pulse Clear:** On connect, `pending_lightbar_init = true` causes the worker to write the standalone `build_lightbar_init_common()` packet BEFORE any merged `OutputPacketSpec` packet.
  - **Worker Loop:** Wakes on pending output notifications or short `4ms` `hid_read_timeout` ticks; drains up to 64 queued input reports per cycle via `src/core/hid_protocol.cpp` into a mutex-guarded `InputState` snapshot; writes merged `OutputPacketSpec` bytes (with per-device monotonic 4-bit BT sequence counter) whenever `pending_dirty != 0`. Once `stop_requested == true`, skips `hid_read_timeout`, drains any final `pending_dirty != 0` once, closes `hid_device*` before exiting, and signals `exited`. On `hid_read < 0` or `hid_write < 0`, sets `disconnected = true`, closes `hid_device*`, and exits cleanly.
- **Linux `udev` Rule (`packaging/70-dualsense.rules`):**
  - Uses valid single-quoted alternation syntax:
    - USB: `KERNEL=="hidraw*", SUBSYSTEM=="hidraw", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="0ce6|0df2", TAG+="uaccess"`
    - Bluetooth: `KERNEL=="hidraw*", SUBSYSTEM=="hidraw", KERNELS=="*054C:0CE6*|*054C:0DF2*", TAG+="uaccess"`
  - Verified in Linux CI with `udevadm verify packaging/70-dualsense.rules` (never recommends `MODE="0666"`).

### 4.3 Editor, Headless, & Test Isolation
- Hardware backend initialization is **lazy** (deferred until first `poll()` or active output/query call — never at `MODULE_INITIALIZATION_LEVEL_SCENE` library load, and `flush()` / `reset()` / `reset_all()` / `shutdown()` remain no-ops when uninitialized!).
- Backend selection automatically uses **`NullBackend`** (0 devices, zero OS/HID calls) when ANY of:
  1. `Engine::get_singleton()->is_editor_hint()` is true,
  2. `DisplayServer::get_singleton() == nullptr || DisplayServer::get_singleton()->get_name() == "headless"` (unless env `GODOT_DUALSENSE_ALLOW_HEADLESS_HARDWARE=1`),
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
*(Uses `is_device_connected` — never `is_connected`, avoiding collision with `Object.is_connected(signal, callable)`!)*

| Category | Signature | Notes |
|---|---|---|
| Lifecycle | `poll() -> void` | Pumps backend events, drains inputs, ticks rumble/haptic timers + route-gated 2s keepalive, flushes dirty outputs, emits signals |
| Lifecycle | `flush() -> void` | Immediately flushes any dirty coalesced outputs (no-op if backend not yet initialized) |
| Discovery | `is_device_connected(device_id: int = 0) -> bool` | True if a DualSense occupies `device_id` |
| Discovery | `get_device_count() -> int` | Count of connected DualSense controllers |
| Discovery | `get_device_ids() -> PackedInt32Array` | Sorted active device IDs |
| Discovery | `get_device_name(device_id: int = 0) -> String` | Sanitized name (`"DualSense"` / `"DualSense Edge"`; no serial/MAC/path) |
| Discovery | `get_product_id(device_id: int = 0) -> int` | `0x0CE6`, `0x0DF2`, or `0` if disconnected |
| Discovery | `get_player_index(device_id: int = 0) -> int` | OS player index (`0..3`) if reported, else `-1` |
| Discovery | `get_transport(device_id: int = 0) -> int` | `TRANSPORT_*` (`TRANSPORT_UNKNOWN` if connected via GC without IOKit transport) |
| Battery | `get_battery_level(device_id: int = 0) -> float` | `[0.0, 1.0]` or `-1.0` if unknown |
| Battery | `get_battery_state(device_id: int = 0) -> int` | `BATTERY_*` enum |
| Triggers | `set_trigger_off(side: int, device_id: int = 0) -> void` | Releases resistance |
| Triggers | `set_trigger_feedback(side: int, start: float, strength: float, device_id: int = 0) -> void` | Continuous resistance from `start` |
| Triggers | `set_trigger_weapon(side: int, start: float, end: float, strength: float, device_id: int = 0) -> void` | Crisp snap resistance between `start` and `end` (`end > start` normalized) |
| Triggers | `set_trigger_vibration(side: int, start: float, amplitude: float, frequency: float, device_id: int = 0) -> void` | Trigger motor buzz |
| Triggers | `set_trigger_slope(side: int, start: float, end: float, start_strength: float, end_strength: float, device_id: int = 0) -> void` | Ramping resistance across `[start, end]`, releasing beyond `end` (`end > start` normalized) |
| Haptics | `play_haptic(locality: int, intensity: float, sharpness: float, duration: float = 0.0, device_id: int = 0) -> void` | Dispatches immediately; CoreHaptics on macOS, layered timed rumble on Linux/Windows (`duration` clamped `[0, 5.0]`) |
| Rumble | `set_rumble(weak: float, strong: float, duration: float = 0.0, device_id: int = 0) -> void` | Layered base rumble (`duration <= 0` = continuous; positive clamped `[0, 10.0]`) |
| Lights | `set_lightbar(color: Color, device_id: int = 0) -> void` | RGB lightbar color |
| Lights | `set_player_leds(mask: int, device_id: int = 0) -> void` | 5-bit mask (`bit 0` leftmost .. `bit 4` rightmost) |
| Lights | `set_player_led_count(count: int, device_id: int = 0) -> void` | Symmetric PS5 pattern for `0..5` |
| Lights | `set_mic_led(mode: int, device_id: int = 0) -> void` | `MIC_LED_*` enum |
| Touchpad | `is_touch_active(finger: int = 0, device_id: int = 0) -> bool` | `finger` in `{0, 1}` |
| Touchpad | `get_touch_position(finger: int = 0, device_id: int = 0) -> Vector2` | `[-1, 1]` y-up; `Vector2.ZERO` when inactive |
| Touchpad | `is_touchpad_pressed(device_id: int = 0) -> bool` | Physical touchpad click |
| Buttons | `is_mute_pressed(device_id: int = 0) -> bool` | Mic mute button (`hidapi`; `false` on macOS) |
| Motion | `get_accelerometer(device_id: int = 0) -> Vector3` | Canonical frame (`+X` right, `+Y` up, `+Z` user; flat rest ≈ `(0, -1, 0)` g) |
| Motion | `get_gyroscope(device_id: int = 0) -> Vector3` | Canonical right-hand angular velocity in `rad/s` |
| Control | `reset(device_id: int = 0) -> void` | Immediately releases triggers, stops rumble/haptics, clears LEDs, resets lightbar (no-op if uninitialized) |
| Control | `reset_all() -> void` | Immediately resets all connected devices (no-op if uninitialized) |
| Config | `set_background_input(enabled: bool) -> void` | Opt-in background monitoring on macOS (default `false`) |
| Config | `set_output_route(route: int, device_id: int = 0) -> void` | `ROUTE_*` enum (quiesces outgoing rumble & triggers full sync) |
| Diagnostics | `get_diagnostics(device_id: int = 0) -> Dictionary` | Sanitized per-device `{backend, transport, pairing_status, hid_status, raw_sends, haptics_played, last_haptic_error, route}` |
| Diagnostics | `get_backend_diagnostics() -> Dictionary` | Sanitized backend-level `{backend, initialized, device_count, permission_warning, error}` (works with 0 devices) |

### Addon & Optional Autoload (`addons/godot_dualsense/`)
- `addons/godot_dualsense/godot_dualsense.gdextension` (`compatibility_minimum = "4.3"`, `reloadable = false`, mapping `macos`, `linux.x86_64`, `windows.x86_64`).
- `addons/godot_dualsense/plugin.cfg`, `plugin.gd`, and `dualsense_poller.gd`: parse-safe autoload using dynamic `Engine.get_singleton(&"DualSense")` (zero bare `DualSense` identifier), running `poll()` at `process_priority = -100`, calling `call_deferred("_flush")` for same-frame output delivery, and calling `_ds.call("reset_all")` on `NOTIFICATION_WM_CLOSE_REQUEST`.

---

## 6. Build System, Supply-Chain Security, CI & Testing

### 6.1 CMake (`CMakeLists.txt`) & Local Build (`scripts/build.sh`)
- C++17 (`OBJCXX` on `APPLE`), `CMAKE_POSITION_INDEPENDENT_CODE=ON`, hidden symbol visibility.
- Pinned immutable commit SHAs (verified by build & `git ls-remote`):
  - `godot-cpp`: `fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce` (`refs/tags/godot-4.3-stable`, using its bundled `extension_api.json` — zero `godot --dump-extension-api` drift between local and CI).
  - `hidapi`: `d3013f0af3f4029d82872c1a9487ea461a56dee4` (`refs/tags/hidapi-0.14.0^{}`, `BUILD_SHARED_LIBS=OFF`, `HIDAPI_WITH_LIBUSB=OFF`).
- Options: `DUALSENSE_BUILD_GDEXTENSION=ON`, `DUALSENSE_BUILD_TESTS=ON`, `DUALSENSE_ENABLE_TEST_HOOKS=OFF` (strictly `OFF` by default and in `release.yml`).
- Outputs:
  - macOS (`CMAKE_OSX_ARCHITECTURES="arm64;x86_64"`, `CMAKE_OSX_DEPLOYMENT_TARGET=12.3`, `-fobjc-arc`, `-Wl,-dead_strip`): `libgodot_dualsense.macos.dylib`
  - Linux: `libgodot_dualsense.linux.x86_64.so` (linked with `-Wl,-z,nodelete`)
  - Windows: `godot_dualsense.windows.x86_64.dll`
- `scripts/build.sh` clones/verifies exact pinned `godot-cpp` SHA into `third_party/godot-cpp`, runs CMake Release + `ctest --output-on-failure`, copies + strips + ad-hoc codesigns `libgodot_dualsense.macos.dylib` into `addons/godot_dualsense/bin/`, and checks `lipo -info`.
- Compiled binaries (`addons/godot_dualsense/bin/*.dylib|*.so|*.dll`), `build/`, `.tmp/`, and `third_party/` are gitignored in `godot-dualsense` (distributed via GitHub Releases zips + `SHA256SUMS.txt`). Game repos (`robot-battler`, `dualsense-defusal`) install the built `addons/godot_dualsense/` folder locally (initially macOS universal `.dylib`, with a clear README/script note on syncing Linux/Windows binaries from GitHub Releases before exporting to those OSes).

### 6.2 GitHub Actions (`.github/workflows/ci.yml` & `release.yml`)
- Runners: `macos-15`, `ubuntu-latest` (installs `libudev-dev`, runs `udevadm verify packaging/70-dualsense.rules` and `readelf -d addons/godot_dualsense/bin/libgodot_dualsense.linux.x86_64.so | grep -q NODELETE`), `windows-latest`.
- Top-level `permissions: contents: read`; `contents: write` ONLY on the release publish job triggered by `v*` tags. No `pull_request_target`.
- Every third-party action pinned to a full 40-char commit SHA.
- CI downloads Godot 4.7 binary verified by SHA256 checksum to run `scripts/run_godot_tests.sh`.
- `release.yml` builds all 3 OSes (`DUALSENSE_ENABLE_TEST_HOOKS=OFF`), packages `godot-dualsense-<tag>.zip` containing `addons/godot_dualsense/`, `packaging/70-dualsense.rules`, `LICENSE`, `README.md`, generates `SHA256SUMS.txt`, and publishes both to the GitHub Release.

### 6.3 Native C++ & Headless Godot Test Suites
- **`tests/cpp/` (`dualsense_core_tests`):**
  1. IEEE CRC32 (`"123456789"` → `0xCBF43926`) and BT `0x31` output CRC (`0xA2` prefix).
  2. All 5 trigger encodings (`off`, `feedback`, `weapon`, `vibration`, `slope` ramping `[from, to]` with zones `> to` zeroed + float32 `normalize_range` including `(0.5, 0.500000001)` and `(0.99999999, 1.0)`), `strength == 0` → `Off`, NaN/Inf/out-of-range sanitization.
  3. USB `0x02` (48B) & BT `0x31` (78B) output builders, standalone `build_lightbar_init_common()` (`b[39]=0x02, b[41]=0x02`, no RGB flag), player LED masks (`count 2 -> 0b01010 = 10`, etc.), mic LED, lightbar, rumble flags.
  4. USB `0x01` (64B) & BT `0x31` (78B) input decoders: BT 60-byte truncated `0x31` rejected; BT `0x31` corrupted CRC rejected; BT `0x31` mic frame (`buf[1] & 0x02 != 0`) rejected; short 10B `0x01` rejected; gyro `±1440 -> ±pi / 2` rad/s; accel canonical transforms (`hid_accel_to_canonical` AND `gcmotion_accel_to_canonical` for BOTH `hasGravityAndUserAcceleration == true` and total-only `false`); touchpad dual-finger + inactive bit `0x80` + `mute_pressed`; battery states.
  5. `DualSenseManager` + `MockBackend`:
     - Connect/disconnect event queue, lowest-unused ID reuse, multi-controller isolation, reversed discovery (`GC A,B` vs `HID B,A`) disabling raw HID on ambiguous slots without cross-wiring.
     - Structured per-dirty-bit field merging (orthogonal `DIRTY_LIGHTBAR` + `DIRTY_LEFT_TRIGGER` merged without drop; `ROUTE_RAW_HID -> ROUTE_AUTO` with active rumble + player LEDs while writer queue has not yet drained preserves raw `(0, 0)` rumble clear; standalone `lightbar_init` sent before RGB; `needs_full_sync` replay on late attach / failed write).
     - Layered `base_rumble` + `haptic_overlay` (`max` composition; overlay expiry preserves base rumble), route-gated 2000ms HID keepalive (NOT fired when `uses_hid_rumble == false`), `on_route_changing` quiescing old route rumble before replay.
     - Duration clamping (`1e300`, `+Inf`, `-Inf`, `NaN`) and invalid int/enum/index matrix (`-1`, `max+1`, `INT64_MAX`).
     - Threading & teardown safety: (a) write blocking past the shared `250ms` deadline during `shutdown()` with `module_pinned == true` proves handle/manager/context are NOT closed/freed while writer is still in flight, and proves shared cleanup (`IOHidManagerHolder` / handle destructor) closes and releases **exactly once** after the delayed write finishes; (b) `module_pinned == false` during a delayed write proves `shutdown()` falls back to blocking `join()` without detaching; (c) macOS removal notification arriving during an in-flight write AND `hidapi` read failure while a write is queued prove no premature close/free before the writer finishes; (d) exact 6-step `shutdown()` sequence (including final reset drain on `stop_requested`) when workers exit cleanly.
- **`tests/godot/` + `scripts/run_godot_tests.sh`:**
  - Runs headless Godot 4.7 foreground with temp `HOME=`, hard-failing on `SCRIPT ERROR`, `Parse Error`, or zero passing checks (`godot-project-workflow`).
  - Verifies `Engine.has_singleton(&"DualSense")`, `DualSense` cannot be `.new()`-instantiated, all methods/constants/signals exist, `get_backend_diagnostics()` reports `"null"` in headless mode (no real hardware actuated), invalid IDs/enums/NaN/Inf/INT64_MAX are safe no-ops, and Godot exits with zero leaked objects.

---

## 7. Consumer Migrations

### 7.1 `robot-battler` (`/Users/sean/sites/robot-battler`)
1. Install built `addons/godot_dualsense/` and remove `addons/dualsense_triggers/` and `native/dualsense_triggers/`.
2. Update `arena/controller_feedback.gd`:
   - Resolve `_backend = Engine.get_singleton(&"DualSense")` when `Engine.has_singleton(&"DualSense")` (keeping injectable `_backend` / static `_apply_to_backend` for `FakeBackend` unit tests).
   - Replace `ClassDB.class_exists(&"DualSenseTriggers")` with `Engine.has_singleton(&"DualSense")` in `has_trigger_backend()`; call `_backend.call("poll")` in `_process`, `_backend.call("is_device_connected", 0)` in `_can_send_triggers()` (retaining `is_dualsense()`), and `_backend.call("flush")` after applying trigger changes in `update_triggers()` (zero 1-frame lag).
   - Map `set_trigger_off`, `set_trigger_feedback`, `set_trigger_weapon`, `set_trigger_vibration` in `_apply_to_backend`.
   - Keep `Input.start_joy_vibration` and `Input.set_joy_light` for generic pads (do NOT dual-drive lightbar via both `Input.set_joy_light` and `DualSense.set_lightbar`).
3. Update `tests/integration/test_controller_feedback.gd` for the new `DualSense` method names and add a test confirming `Engine.has_singleton(&"DualSense")` loads cleanly in Godot 4.7.
4. Update `tools/build_dualsense_ext.sh` to build & sync `addons/godot_dualsense/` from `/Users/sean/sites/godot-dualsense` (overrideable via `GODOT_DUALSENSE_DIR`).
5. Run `tools/run_tests.sh` and confirm 100% pass with 0 `SCRIPT ERROR`s.

### 7.2 `dualsense-defusal` (`/Users/sean/sites/dualsense-defusal`)
1. Install built `addons/godot_dualsense/` into `game/addons/godot_dualsense/`.
2. Refactor `game/scripts/pad.gd`:
   - Remove UDP sockets (`_out`, `_in`, `SEND_PORT`, `RECV_PORT`) and `DefusalBridge` process spawning (`_launch_bridge`, `BRIDGE_PATHS`).
   - Resolve `_ds = Engine.get_singleton(&"DualSense") if Engine.has_singleton(&"DualSense") else null` (injectable via `_ds` for unit tests in `test_pad.gd`, matching `robot-battler`'s `FakeBackend` pattern!).
   - **Parse-safe fallback (zero bare `DualSense.*` identifiers):** Mirror integer constants locally so `pad.gd` parses and falls back to keyboard/mouse/generic gamepad cleanly even when the native binary is absent.
   - **Complete button mapping:** Add `"create": JOY_BUTTON_BACK`, `"l3": JOY_BUTTON_LEFT_STICK`, `"r3": JOY_BUTTON_RIGHT_STICK`, `"ps": JOY_BUTTON_GUIDE` to `JOY` (keeping `touchpad` via both `JOY_BUTTON_TOUCHPAD` and `_ds.call("is_touchpad_pressed", 0)`).
   - Preserve EVERY public property and method consumed by `main.gd`: `connected`, `is_bluetooth`, `bridge_running` (`_ds != null`), `touch`, `accel`, `shake`, `haptic_error`, `recent_haptics`, `mouse_delta`, `skip_title`, `route`, `hid_status`, `now()`, `outputs()`, `down()`, `just()`, `move()`, `look()`, `l2()`, `r2()`, `key_r2()`, `trigger_off()`, `trigger_feedback()`, `trigger_weapon()`, `trigger_vibration()`, `cycle_route()`, `reset_outputs()`, `set_light()`, `set_triggers()`, `set_leds()` (passing count `0..5` → `LED_MASKS[count]` once via `set_player_leds`), `set_mic_light()`, `haptic()`, and `sound()` (documented intentional no-op since USB controller speaker tick is removed while `main.gd` plays local tick audio) — plus new additive `trigger_slope()`.
   - Call `_ds.call("poll")` early (`process_priority = -100`), schedule `call_deferred("_flush_outputs")` for same-frame flushing after `main.gd` runs, and call `_ds.call("reset", 0)` immediately on `NOTIFICATION_WM_CLOSE_REQUEST` / `NOTIFICATION_PREDELETE`.
   - Leave `Bridge/` and `App/` intact (`Bridge` consumes `App` sources per `project.yml`; the SwiftUI `App` target is independent of `Bridge`).
3. Add `game/tests/test_pad.gd` testing (a) real `Engine.has_singleton(&"DualSense")` smoke check in headless Godot 4.7, and (b) injectable `_ds` fake verifying `set_leds(2)` → mask `10` sent once, trigger/route/haptic translation, Create + D-pad input with no UDP, and parse-safe fallback when `_ds == null`. Run `test_defusal.gd`, `test_lab.gd`, and `test_pad.gd` in headless Godot 4.7 with 0 `SCRIPT ERROR`s.

---

## 8. Portfolio Manifest (`.site/project.md`)
Create `/Users/sean/sites/godot-dualsense/.site/project.md` following `/Users/sean/sites/personal-site/docs/project-manifest.md` (tagline ≤ 90 chars, MIT license, `status: working` or omitted on ship, no `updated`/`featured`).

---

## 9. Verification Plan
1. `ctest --output-on-failure`: 100% pass on all `dualsense_core_tests`.
2. `scripts/build.sh`: compiles universal `arm64 + x86_64` macOS `libgodot_dualsense.macos.dylib` against pinned `godot-cpp` `godot-4.3-stable`, strips & ad-hoc signs, verifies with `lipo -info`.
3. `scripts/run_godot_tests.sh`: headless Godot 4.7 loads `DualSense`, verifies all bindings/constants/safety/headless isolation, exits cleanly with 0 `SCRIPT ERROR` / `Parse Error` / leaked instances.
4. Consumer verification in headless Godot 4.7: `robot-battler/tools/run_tests.sh` passes 100%; `dualsense-defusal/game/tests/{test_defusal,test_lab,test_pad}.gd` pass 100%.
5. Cold cross-vendor diff verification panel (`swarm-godot-dualsense`): unanimous PASS (`swarm verdicts --sha <HEAD>` exit 0).
