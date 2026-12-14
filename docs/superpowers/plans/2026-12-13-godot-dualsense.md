# `godot-dualsense` Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use ml:executing-plans to implement this plan task-by-task; it runs the plan through swarm when `## Tracks` lists several sizeable tracks. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build the standalone open-source Godot 4.3–4.7+ DualSense GDExtension (`/Users/sean/sites/godot-dualsense`) with a pure C++17 protocol/manager core, macOS (`GameController` + `CoreHaptics` + `IOKit`) and Linux/Windows (`hidapi`) backends, universal macOS build, CI/release packaging, demo & headless Godot tests, and migrate both `robot-battler` and `dualsense-defusal` to consume it.

**Architecture:** `src/core/` holds zero-dependency C++17 wire codecs, canonical IMU transforms, single-owner desired-state diffing, layered rumble/haptics arbitration, and a mockable `DualSenseBackend` interface tested natively via CTest. `src/platform/` implements `MacOSBackend`, `HidApiBackend`, `NullBackend`, and OS module pinning. `src/godot/` binds an abstract `DualSense` Engine singleton with strict validation and lazy editor/headless isolation.

**Tech Stack:** C++17, Objective-C++17 (ARC, `GameController`, `CoreHaptics`, `IOKit`), static `hidapi` (`d3013f0af3f4029d82872c1a9487ea461a56dee4`), `godot-cpp` (`fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce`, `godot-4.3-stable`), CMake + CTest, GDScript / Godot `4.7.stable.official`, GitHub Actions.

**Spec:** `docs/superpowers/specs/2026-12-13-godot-dualsense-design.md` (Rev 5, commit `a7faf75`, target `plan-1f02c12781d6`, 4/4 unanimous PASS)

## Global Constraints

- `src/core/` MUST NOT `#include` any Godot, Apple, `hidapi`, or OS-specific header.
- `DualSense` binds `is_device_connected(device_id)` (NEVER `is_connected`, which collides with `Object.is_connected`) and registers with `GDREGISTER_ABSTRACT_CLASS(DualSense)`.
- `compatibility_minimum = "4.3"` and `reloadable = false` in `addons/godot_dualsense/godot_dualsense.gdextension`; build against pinned `godot-cpp` `fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce` bundled `extension_api.json` (`CMAKE_OSX_DEPLOYMENT_TARGET=12.3`, `CMAKE_POSITION_INDEPENDENT_CODE=ON`, Linux `-Wl,-z,nodelete`).
- Pin `hidapi` to commit `d3013f0af3f4029d82872c1a9487ea461a56dee4` (`BUILD_SHARED_LIBS=OFF`, `HIDAPI_WITH_LIBUSB=OFF`).
- `DUALSENSE_ENABLE_TEST_HOOKS` defaults `OFF` and MUST be `OFF` in `release.yml`.
- All integer enums/indices (`side`, `locality`, `mic_led`, `route`, `finger`, `device_id`) validated before casts/indexing; all durations clamped in `DualSenseManager` (`[0, 10.0]` rumble, `[0, 5.0]` haptic) before `int64_t` ms conversion; all floats sanitized against `NaN`/`Inf`.
- Never expose hardware serials, BT MACs, or `/dev/hidraw*`/IOKit paths in names, diagnostics, or logs; `last_haptic_error` reports `NSError` domain + integer code only.
- In `MacWriterState`, declare `std::shared_ptr<IOHidManagerHolder>` BEFORE any `std::shared_ptr<IOHidHandle>` containers so C++ reverse destruction drops device handles before `IOHIDManagerClose`.

## Review Focus

- Bluetooth `0x31` input reports shorter than 78 bytes or with bad CRC32 must fail closed (`false`), never leak partial sensor state.
- `ROUTE_RAW_HID -> ROUTE_AUTO` switch with active rumble + player LEDs while writer queue has not drained must preserve raw `(0, 0)` rumble clear via per-dirty-bit field merging.
- `normalize_range` with `(0.5, 0.500000001)` and `(0.99999999, 1.0)` must produce strict `float32` `end > start` before native `GCDualSenseAdaptiveTrigger` calls.
- Delayed write past the shared `250ms` shutdown deadline must detach ONLY when `module_pinned == true` (closing/releasing manager & handles exactly once after completion), and fall back to blocking `join()` when `module_pinned == false`.
- `dualsense-defusal`'s `pad.gd` and `dualsense_poller.gd` must have zero bare `DualSense.*` identifiers so they parse cleanly without the native binary, and `pad.gd` must map `create`, `l3`, `r3`, and `ps` via Godot `Input` joypad buttons.

## Tracks

- **Track A (`w-core`)**: Tasks 1–2 — owns `CMakeLists.txt`, `src/core/*`, `tests/cpp/*`
- **Track B (`w-addon-ci`)**: Tasks 3–4 — owns `LICENSE`, `README.md`, `project.godot`, `addons/godot_dualsense/*`, `packaging/70-dualsense.rules`, `demo/*`, `tests/godot/*`, `scripts/*`, `.github/workflows/*`, `.site/project.md`
- **Track C (`w-native`)**, `after: w-core, w-addon-ci`: Tasks 5–6 — owns `src/platform/*`, `src/godot/*` (plus local macOS build & headless Godot 4.7 verification)
- **Track D (`w-migrate-rb`)**, `after: w-native`: Task 7 — owns `/Users/sean/sites/robot-battler` migration
- **Track E (`w-migrate-dd`)**, `after: w-native`: Task 8 — owns `/Users/sean/sites/dualsense-defusal` migration

---

### Task 1: Pure C++17 Protocol Core & CMake Build (`w-core`)

**Files:**
- Create: `CMakeLists.txt`
- Create: `src/core/types.h`
- Create: `src/core/hid_protocol.h`
- Create: `src/core/hid_protocol.cpp`
- Test: `tests/cpp/test_main.cpp`, `tests/cpp/test_protocol.cpp`

**Interfaces:**
- Produces:
  - `namespace godot_dualsense::core`:
    - Constants: `kVendorId = 0x054C`, `kProductIdDualSense = 0x0CE6`, `kProductIdDualSenseEdge = 0x0DF2`, `kMaxDevices = 16`, `kTriggerBytesSize = 11`, `kCommonReportSize = 47`, `kUsbOutputReportSize = 48`, `kBtOutputReportSize = 78`, `kUsbInputMinSize = 64`, `kBtInputMinSize = 78`
    - Enums: `TriggerSide` (`Left=0, Right=1`), `TriggerMode` (`Off=0, Feedback, Weapon, Vibration, Slope`), `HapticLocality` (`Handles=0..RightTrigger=4`), `MicLedMode` (`Off=0, On=1, Pulse=2`), `Transport` (`None=0, Usb=1, Bluetooth=2, Unknown=3`), `BatteryState` (`Unknown=0, Discharging=1, Charging=2, Full=3`), `OutputRoute` (`Auto=0, RawHid=1, Both=2`), `DirtyFlags` bitmask (`DIRTY_LEFT_TRIGGER..DIRTY_RUMBLE`)
    - Validation/sanitization: `sanitize_unit(double)`, `sanitize_nonneg(double, double)`, `normalize_range(double start, double end) -> NormalizedRange { float start; float end; }`, `validate_*` helpers returning `std::optional<Enum>`
    - Structs: `Vec2`, `Vec3`, `Rgb`, `RumbleState`, `TriggerEffect`, `OutputState`, `PendingWriteSlot` (with `merge_dirty(uint32_t dirty, const OutputState& state)`), `InputState`, `DeviceDiagnostics`, `BackendDiagnostics`
    - Protocol functions: `crc32_ieee`, `encode_trigger`, `player_led_mask(int count)`, `build_common_output(const OutputState&, uint32_t dirty_mask)`, `build_lightbar_init_common()`, `build_usb_output(const std::array<uint8_t, 47>&)`, `build_bt_output(const std::array<uint8_t, 47>&, uint8_t seq)`, `decode_usb_input(const uint8_t*, size_t, InputState&)`, `decode_bt_input(const uint8_t*, size_t, InputState&)`, `hid_accel_to_canonical(int16_t, int16_t, int16_t)`, `hid_gyro_to_canonical(int16_t, int16_t, int16_t)`, `gcmotion_accel_to_canonical(bool has_grav_user, Vec3 grav, Vec3 user, Vec3 total)`

- [ ] **Step 1:** Write `CMakeLists.txt` with `dualsense_core` static library, `DUALSENSE_BUILD_TESTS` (`dualsense_core_tests` + `enable_testing()`/`add_test`), and `DUALSENSE_BUILD_GDEXTENSION` (`godot_dualsense` shared library with macOS universal `12.3` + `-fobjc-arc` + `-Wl,-dead_strip`, Linux `-fPIC` + `-Wl,-z,nodelete` + FetchContent `hidapi` pinned to `d3013f0af3f4029d82872c1a9487ea461a56dee4`, Windows `hidapi`, `DUALSENSE_ENABLE_TEST_HOOKS` default `OFF`).
- [ ] **Step 2:** Write `tests/cpp/test_main.cpp` (lightweight zero-dependency test harness) and `tests/cpp/test_protocol.cpp` covering IEEE CRC32, all 5 trigger encodings (including slope ending at `end` + float32 `(0.5, 0.500000001)` & `(0.99999999, 1.0)`), NaN/Inf clamping, USB/BT output framing + standalone `build_lightbar_init_common()`, `player_led_mask`, USB/BT input decoding (60B truncated BT rejected, bad CRC rejected, mic bit `0x02` rejected, short 10B rejected), gyro `±1440 -> ±pi/2`, canonical accel transforms (`hid` + `gcmotion` both split and total-only), touchpad + mute + battery.
- [ ] **Step 3:** Implement `src/core/types.h`, `src/core/hid_protocol.h`, `src/core/hid_protocol.cpp`.
- [ ] **Step 4:** Build & verify: `cmake -S . -B build-core -DDUALSENSE_BUILD_GDEXTENSION=OFF -DDUALSENSE_BUILD_TESTS=ON && cmake --build build-core && ctest --test-dir build-core --output-on-failure`. Expected: 100% pass.

---

### Task 2: `DualSenseBackend`, `DualSenseManager`, & `MockBackend` Lifecycle Tests (`w-core`)

**Files:**
- Create: `src/core/backend.h`
- Create: `src/core/manager.h`
- Create: `src/core/manager.cpp`
- Create: `src/core/mock_backend.h`
- Create: `src/core/mock_backend.cpp`
- Test: `tests/cpp/test_manager.cpp`

**Interfaces:**
- Consumes: Task 1 (`types.h`, `hid_protocol.h`)
- Produces:
  - `DualSenseBackend`: `initialize()`, `shutdown()`, `poll_backend(int64_t now_ms, std::vector<BackendDeviceSnapshot>& devices_out)`, `apply_output(int backend_slot, const OutputState& state, uint32_t dirty_mask, OutputRoute route, bool immediate)`, `uses_hid_rumble(int backend_slot, OutputRoute route) const`, `play_native_haptic(int backend_slot, HapticLocality loc, double intensity, double sharpness, double duration)`, `on_route_changing(int backend_slot, OutputRoute old_route, OutputRoute new_route)`, `set_background_input(bool enabled)`, `get_device_diagnostics(int backend_slot) const`, `get_backend_diagnostics() const`
  - `DualSenseManager`: full public API backing `DualSense` singleton, lazy-init gating (no-op on `flush`/`reset`/`reset_all`/`shutdown` if uninitialized), `poll(int64_t now_ms) -> std::vector<DeviceEvent>`, `flush()`, layered `base_rumble` + `haptic_overlay`, 2000ms route-gated HID keepalive, per-dirty-bit merging helper, `MockBackend` with controllable worker latency, pin flag, read-failure during queued write, and 6-step shutdown trace.

- [ ] **Step 1:** Write `tests/cpp/test_manager.cpp` testing:
  - Connect/disconnect events, lowest-unused ID reuse, multi-controller isolation, reversed discovery disabling raw HID on ambiguous slots.
  - Structured per-dirty-bit merging (`DIRTY_LIGHTBAR` + `DIRTY_LEFT_TRIGGER` never dropped; `ROUTE_RAW_HID -> ROUTE_AUTO` with active rumble + player LEDs preserves raw `(0,0)` clear).
  - Standalone `lightbar_init` before RGB, `needs_full_sync` replay on late attach / failed write.
  - Layered `base_rumble` + `haptic_overlay` (`max` composition; overlay expiry restores base rumble); 2000ms keepalive ONLY when `uses_hid_rumble == true`; `on_route_changing` quiescing old route.
  - Duration clamping (`1e300`, `+Inf`, `-Inf`, `NaN`) and invalid int/enum/index matrix (`-1`, `max+1`, `INT64_MAX`).
  - Lazy-init no-ops for `flush`/`reset`/`reset_all`/`shutdown` when uninitialized.
  - Shutdown & concurrency safety: (a) write blocking past shared 250ms with `module_pinned == true` detaches cleanly and runs shared cleanup exactly once after delayed write completes; (b) `module_pinned == false` falls back to blocking `join()`; (c) macOS removal during in-flight write AND `hidapi` read failure while write is queued do not prematurely close/free; (d) exact 6-step shutdown sequence with final reset drain on `stop_requested`.
- [ ] **Step 2:** Implement `src/core/backend.h`, `src/core/manager.h`, `src/core/manager.cpp`, `src/core/mock_backend.h`, `src/core/mock_backend.cpp`.
- [ ] **Step 3:** Build & run `ctest --test-dir build-core --output-on-failure`. Expected: 100% pass.

---

### Task 3: Addon Packaging, MIT License, `udev` Rules, Scripts, & CI Workflows (`w-addon-ci`)

**Files:**
- Create: `LICENSE` (MIT)
- Create: `README.md`
- Create: `project.godot`
- Create: `addons/godot_dualsense/godot_dualsense.gdextension` (`compatibility_minimum = "4.3"`, `reloadable = false`)
- Create: `addons/godot_dualsense/plugin.cfg`
- Create: `addons/godot_dualsense/plugin.gd`
- Create: `addons/godot_dualsense/dualsense_poller.gd` (parse-safe `Engine.get_singleton(&"DualSense")`, `process_priority = -100`, `call_deferred("_flush")`, `reset_all()` on close)
- Create: `addons/godot_dualsense/build_profile.json`
- Create: `packaging/70-dualsense.rules` (`TAG+="uaccess"`, single-quoted alternation `0ce6|0df2` and `*054C:0CE6*|*054C:0DF2*`)
- Create: `scripts/build.sh` (pinned `godot-cpp` SHA `fbbf9ec4efd8f1055d00edb8d926eef8ba4c2cce`, CMake Release + CTest + strip + ad-hoc sign + `lipo -info`)
- Create: `scripts/run_godot_tests.sh` (foreground Godot 4.7 headless runner with temp `HOME=`, hard fail on `SCRIPT ERROR`, `Parse Error`, or zero passing checks)
- Create: `.github/workflows/ci.yml` (`macos-15`, `ubuntu-latest` + `libudev-dev` + `udevadm verify` + `readelf -d … | grep -q NODELETE`, `windows-latest`; SHA-pinned actions; `permissions: contents: read`; Godot 4.7 SHA256 verification)
- Create: `.github/workflows/release.yml` (`v*` tags, `contents: write` on publish job only, `DUALSENSE_ENABLE_TEST_HOOKS=OFF`, zip + `SHA256SUMS.txt`)
- Create: `.site/project.md` (portfolio manifest per `/Users/sean/sites/personal-site/docs/project-manifest.md`, tagline ≤ 90 chars)

- [ ] **Step 1:** Create all addon, packaging, script, CI, docs, and manifest files matching the spec's exact SHA pins, `udev` syntax, and security rules.
- [ ] **Step 2:** Verify shell scripts (`bash -n scripts/build.sh scripts/run_godot_tests.sh`), validate YAML syntax of `.github/workflows/*.yml`, and check `project.md` tagline ≤ 90 chars.

---

### Task 4: Interactive Demo Bench & Headless Godot 4.7 Test Suite (`w-addon-ci`)

**Files:**
- Create: `demo/bench.tscn`
- Create: `demo/bench.gd`
- Create: `tests/godot/test_dualsense.gd`

**Interfaces:**
- Consumes: `DualSense` singleton API from spec §5 (using parse-safe `Engine.get_singleton(&"DualSense")` in tests where appropriate, plus verifying singleton & constants exist)

- [ ] **Step 1:** Build `demo/bench.tscn` & `demo/bench.gd` (interactive Godot 4.7 inspector UI testing all 5 trigger modes, CoreHaptics localities, direct rumble, lightbar color picker, 5 player LEDs, mic LED, dual-finger touchpad visualizer, accel/gyro readout, battery, transport, output route selector, and diagnostics panel — parse-safe fallback notice if binary not yet built).
- [ ] **Step 2:** Write `tests/godot/test_dualsense.gd` (standalone `SceneTree` test script runnable via `scripts/run_godot_tests.sh`): verifies `Engine.has_singleton(&"DualSense")`, `ClassDB.can_instantiate(&"DualSense") == false`, all bound methods/constants/signals exist, `get_backend_diagnostics()["backend"] == "null"` in headless mode, invalid IDs/enums/`NAN`/`INF`/`9223372036854775807` are safe no-ops, and prints `PASS: N checks` cleanly on exit.

---

### Task 5: OS Backends (`MacOSBackend`, `HidApiBackend`, `NullBackend`, Module Pinning) (`w-native`, `after: w-core, w-addon-ci`)

**Files:**
- Create: `src/platform/module_pin.h`
- Create: `src/platform/module_pin.cpp`
- Create: `src/platform/null_backend.h`
- Create: `src/platform/null_backend.cpp`
- Create: `src/platform/macos_backend.h`
- Create: `src/platform/macos_backend.mm`
- Create: `src/platform/hidapi_backend.h`
- Create: `src/platform/hidapi_backend.cpp`

**Interfaces:**
- Consumes: `src/core/types.h`, `src/core/hid_protocol.h`, `src/core/backend.h`
- Produces: `create_platform_backend()`, `create_null_backend()`, `pin_current_module() -> bool`

- [ ] **Step 1:** Implement `module_pin.*` (Linux always true via `-Wl,-z,nodelete`; Windows `GetModuleHandleExW(...PIN)`; macOS `dladdr` + `dlopen(RTLD_NOLOAD | RTLD_NODELETE)`) and `null_backend.*`.
- [ ] **Step 2:** Implement `macos_backend.*`:
  - `GameController` input only (no `IOHIDDeviceRegisterInputReportCallback`), `sensorsActive = YES` when `sensorsRequireManualActivation`, `hasGravityAndUserAcceleration` split vs `motion.acceleration`, `set_background_input` default `NO`.
  - `IOHIDManager` filtered to `0x054C` / `{0x0CE6, 0x0DF2}` / `kHIDPage_GenericDesktop` / `kHIDUsage_GD_GamePad`, main RunLoop callbacks -> mutex queue, `std::shared_ptr<IOHidManagerHolder>` declared BEFORE `std::shared_ptr<IOHidHandle>` containers in `MacWriterState`.
  - Strict single-pair raw HID policy (`> 1` DualSense -> `pairing_status = "ambiguous"`, raw HID disabled on ambiguous slots).
  - Full `ROUTE_AUTO` / `ROUTE_RAW_HID` / `ROUTE_BOTH` matrix, standalone `build_lightbar_init_common()` ONLY when entering `ROUTE_RAW_HID`, per-dirty-bit coalescing in writer thread, looping `CHHapticAdvancedPatternPlayer` for continuous rumble, atomic `engine_needs_restart` handlers, `NSError` domain+code diagnostics only, pin-gated shared-250ms 6-step `shutdown()`.
- [ ] **Step 3:** Implement `hidapi_backend.*` (compiled on Linux & Windows):
  - Main-thread 250ms `hid_enumerate` filtered to `{0x0CE6, 0x0DF2}` + `usage_page == 0x0001 && usage == 0x0005` (or Linux `usage_page == 0 && interface_number == 3`), sanitized `EACCES` diagnostic.
  - Per-device `std::shared_ptr<HidDeviceWorker>` exclusively owning `hid_device*` for unconditional BT feature report `0x05` (64B), standalone lightbar boot-pulse clear, 4ms non-blocking `hid_read_timeout` (up to 64 reports/tick), per-dirty-bit merged `hid_write`, stop-requested final reset drain, and pin-gated shared-250ms 6-step `shutdown()`.

---

### Task 6: Godot GDExtension Singleton & Local Universal Build + Verification (`w-native`, `after: w-core, w-addon-ci`)

**Files:**
- Create: `src/godot/dualsense_singleton.h`
- Create: `src/godot/dualsense_singleton.cpp`
- Create: `src/godot/register_types.h`
- Create: `src/godot/register_types.cpp`

**Interfaces:**
- Consumes: `src/core/manager.h`, `src/platform/*`
- Produces: `godot_dualsense_library_init`, Godot singleton `DualSense` (`GDREGISTER_ABSTRACT_CLASS`)

- [ ] **Step 1:** Implement `dualsense_singleton.*` binding every constant, signal (`device_connected`, `device_disconnected`), and method from spec §5, with strict int/enum/index validation BEFORE entering core, lazy backend init selecting `NullBackend` when `Engine::is_editor_hint()`, `DisplayServer::get_singleton() == nullptr`, `DisplayServer == "headless"` (unless `GODOT_DUALSENSE_ALLOW_HEADLESS_HARDWARE=1`), or `GODOT_DUALSENSE_BACKEND=null`, and clean `uninitialize_module` calling `shutdown()`, `unregister_singleton("DualSense")`, and `memdelete(singleton)`.
- [ ] **Step 2:** Implement `register_types.*` calling `pin_current_module()` on init and registering `DualSense` at `MODULE_INITIALIZATION_LEVEL_SCENE`.
- [ ] **Step 3:** Run `./scripts/build.sh` (verifying CTest 100% pass, universal `arm64 x86_64` `addons/godot_dualsense/bin/libgodot_dualsense.macos.dylib`, strip + ad-hoc codesign) AND `./scripts/run_godot_tests.sh` (verifying live Godot 4.7 load, 0 `SCRIPT ERROR`, 0 `Parse Error`, 0 leaked objects).

---

### Task 7: Migrate `robot-battler` to `addons/godot_dualsense/` (`w-migrate-rb`, `after: w-native`)

**Files (`/Users/sean/sites/robot-battler`):**
- Create: `addons/godot_dualsense/` (synced from `/Users/sean/sites/godot-dualsense/addons/godot_dualsense/` including built universal `.dylib`)
- Delete: `addons/dualsense_triggers/`, `native/dualsense_triggers/`
- Modify: `arena/controller_feedback.gd`
- Modify: `tests/integration/test_controller_feedback.gd`
- Modify: `tools/build_dualsense_ext.sh`

- [ ] **Step 1:** Sync `addons/godot_dualsense/` into `robot-battler` and remove legacy `addons/dualsense_triggers/` + `native/dualsense_triggers/`.
- [ ] **Step 2:** Update `arena/controller_feedback.gd`: `Engine.has_singleton(&"DualSense")` / `Engine.get_singleton(&"DualSense")`, `_process` calls `_backend.call("poll")`, `_can_send_triggers` calls `_backend.call("is_device_connected", 0)`, `_apply_to_backend` calls `set_trigger_off`/`feedback`/`weapon`/`vibration`, `update_triggers` calls `_backend.call("flush")` after changes; keep `Input.set_joy_light` without dual-driving `DualSense.set_lightbar`.
- [ ] **Step 3:** Update `tests/integration/test_controller_feedback.gd` (`FakeBackend` method names + `Engine.has_singleton(&"DualSense")` smoke test) and `tools/build_dualsense_ext.sh`.
- [ ] **Step 4:** Run `/Users/sean/sites/robot-battler/tools/run_tests.sh` in foreground; verify 100% pass and 0 `SCRIPT ERROR` / `Parse Error`.

---

### Task 8: Migrate `dualsense-defusal` to `addons/godot_dualsense/` (`w-migrate-dd`, `after: w-native`)

**Files (`/Users/sean/sites/dualsense-defusal`):**
- Create: `game/addons/godot_dualsense/` (synced from `/Users/sean/sites/godot-dualsense/addons/godot_dualsense/` including built universal `.dylib`)
- Modify: `game/scripts/pad.gd`
- Create: `game/tests/test_pad.gd`

- [ ] **Step 1:** Sync `addons/godot_dualsense/` into `dualsense-defusal/game/addons/godot_dualsense/`.
- [ ] **Step 2:** Refactor `game/scripts/pad.gd`: remove UDP sockets & `DefusalBridge` spawning; resolve injectable `_ds = Engine.get_singleton(&"DualSense") if Engine.has_singleton(&"DualSense") else null` with zero bare `DualSense.*` identifiers; add `create`/`l3`/`r3`/`ps` to `JOY`; preserve every public `Pad` property/method + add `trigger_slope()`; poll at `process_priority = -100` and `call_deferred("_flush_outputs")`; call `_ds.call("reset", 0)` on `NOTIFICATION_WM_CLOSE_REQUEST` / `NOTIFICATION_PREDELETE`; document `sound()` as intentional no-op.
- [ ] **Step 3:** Create `game/tests/test_pad.gd` verifying real `Engine.has_singleton(&"DualSense")` smoke check + injectable fake verifying `set_leds(2) -> 10` sent once, trigger/route/haptic translation, Create + D-pad input without UDP, and parse-safe fallback when `_ds == null`.
- [ ] **Step 4:** Run `game/tests/test_defusal.gd`, `game/tests/test_lab.gd`, and `game/tests/test_pad.gd` in headless Godot 4.7; verify 100% pass and 0 `SCRIPT ERROR` / `Parse Error`.
