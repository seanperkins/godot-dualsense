# Godot DualSense

An MIT-licensed GDExtension for DualSense and DualSense Edge controllers over
USB and Bluetooth. The addon targets Godot 4.3 through 4.7 on macOS 12.3+
(Apple silicon and Intel), Linux x86-64, and Windows x86-64.

- Set feedback, weapon, vibration, or slope effects on either adaptive trigger.
- Drive localized haptics, dual-motor rumble, the RGB lightbar, five player
  indicators, and the mic LED. macOS uses CoreHaptics where available. Linux
  and Windows translate haptic events into timed rumble.
- Read both touchpad fingers, touchpad click, motion, battery, and transport.
  The mic-mute button is available on Linux and Windows.
- Select a controller by device ID and inspect backend and per-device diagnostics.
  Use Godot's `Input` API for standard sticks and buttons.

## Install

Download the addon ZIP and `SHA256SUMS.txt` from the project's GitHub Releases
page. Verify the archive against its listed SHA-256, then copy
`addons/godot_dualsense/` into your project's `addons/` directory. Keep the
binaries for every platform you export to. Restart the editor after replacing
the native library.

Godot loads the extension independently of the editor plugin. Enable
**DualSense** in **Project Settings → Plugins** if you want the optional
`DualSensePoller` autoload. It polls before ordinary scene processing, flushes
output after scene processing, and resets outputs on window close. If you
manage the frame loop yourself, call `poll()` before reading input, then
`flush()` after setting outputs.

### Linux controller access

Install the included udev rule and reload the rules, then reconnect the
controller over USB or Bluetooth. The `70-dualsense.rules` file uses
`TAG+="uaccess"` for matching Sony controllers, granting access to the active
local session.

```sh
sudo install -m 0644 packaging/70-dualsense.rules /etc/udev/rules.d/70-dualsense.rules
sudo udevadm control --reload-rules
```

If discovery still fails, check `get_backend_diagnostics()` for
`permission_warning`. On macOS, native triggers, lightbar, and haptics can work
with several controllers, while raw HID features such as the player and mic LEDs
require a single unambiguous controller pair.

## GDScript quickstart

This example uses the optional autoload. Dynamic lookup lets the same scene
load on machines where the native binary is absent.

```gdscript
func _ready() -> void:
	if not Engine.has_singleton(&"DualSense"):
		return
	var ds := Engine.get_singleton(&"DualSense")
	ds.connect(&"device_connected", _configure_controller.bind(ds))
	for id in ds.call(&"get_device_ids"):
		_configure_controller(id, ds)


func _configure_controller(id: int, ds: Object) -> void:
	ds.call(&"set_trigger_feedback", 1, 0.35, 0.65, id) # Right trigger
	ds.call(&"set_lightbar", Color.CORNFLOWER_BLUE, id)
	ds.call(&"set_player_led_count", 2, id)
	ds.call(&"play_haptic", 0, 0.5, 0.4, 0.15, id) # Both handles
```

Device IDs can be reused after disconnect. `reset(id)` and `reset_all()`
immediately dispatch output resets. Editor and headless sessions use a null
backend by default. Run the bench as a normal game to exercise hardware.

## Build and test

Install Git, CMake, Python 3, and a C++17 toolchain. Use Xcode command-line
tools on macOS, install `libudev-dev` on Ubuntu, and use Git Bash with Visual
Studio C++ Build Tools on Windows.

```sh
./scripts/build.sh
./scripts/run_godot_tests.sh
```

The build uses the pinned `godot-cpp` 4.3 API, runs the native CTest suite,
and places the built library in `addons/godot_dualsense/bin/`. On macOS it
builds, strips, and ad-hoc signs a universal library. Test hooks default to off.
The Godot tests run headless against Godot 4.7. Set `GODOT_BIN` to the engine
executable if `godot` is unavailable on your PATH.

Open the source checkout's `project.godot` and run the main scene to use the
hardware bench. The GitHub release ZIP is also the distribution bundle for
Godot's Asset Library. It contains the addon and all supported platform
binaries. The source checkout contains the demo and test suites.

See [LICENSE](LICENSE) for the MIT license.
