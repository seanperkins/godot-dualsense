extends SceneTree

const SINGLETON := &"DualSense"
const INT64_MAX := 9223372036854775807
const METHODS := [
	&"poll", &"flush", &"is_device_connected", &"get_device_count", &"get_device_ids",
	&"get_device_name", &"get_product_id", &"get_player_index", &"get_transport",
	&"get_battery_level", &"get_battery_state", &"set_trigger_off", &"set_trigger_feedback",
	&"set_trigger_weapon", &"set_trigger_vibration", &"set_trigger_slope", &"play_haptic",
	&"set_rumble", &"set_lightbar", &"set_player_leds", &"set_player_led_count", &"set_mic_led",
	&"is_touch_active", &"get_touch_position", &"is_touchpad_pressed", &"is_mute_pressed",
	&"get_accelerometer", &"get_gyroscope", &"reset", &"reset_all", &"set_background_input",
	&"set_output_route", &"get_diagnostics", &"get_backend_diagnostics",
]
const CONSTANTS := {
	&"TRIGGER_LEFT": 0, &"TRIGGER_RIGHT": 1,
	&"LOCALITY_HANDLES": 0, &"LOCALITY_LEFT": 1, &"LOCALITY_RIGHT": 2,
	&"LOCALITY_LEFT_TRIGGER": 3, &"LOCALITY_RIGHT_TRIGGER": 4,
	&"MIC_LED_OFF": 0, &"MIC_LED_ON": 1, &"MIC_LED_PULSE": 2,
	&"TRANSPORT_NONE": 0, &"TRANSPORT_USB": 1, &"TRANSPORT_BLUETOOTH": 2, &"TRANSPORT_UNKNOWN": 3,
	&"BATTERY_UNKNOWN": 0, &"BATTERY_DISCHARGING": 1, &"BATTERY_CHARGING": 2, &"BATTERY_FULL": 3,
	&"ROUTE_AUTO": 0, &"ROUTE_RAW_HID": 1, &"ROUTE_BOTH": 2,
}

var _checks := 0
var _failures := 0
var _device_events := 0


class CountingSingleton extends Object:
	var polls := 0
	var flushes := 0
	var resets := 0

	func poll() -> void:
		polls += 1

	func flush() -> void:
		flushes += 1

	func reset_all() -> void:
		resets += 1


func _initialize() -> void:
	call_deferred(&"_run")


func _run() -> void:
	if not _check(Engine.has_singleton(SINGLETON), "Engine singleton is registered"):
		_finish()
		return
	var ds := Engine.get_singleton(SINGLETON)
	_check(ClassDB.class_exists(SINGLETON), "ClassDB contains the native type")
	_check(not ClassDB.can_instantiate(SINGLETON), "ClassDB forbids instantiation")

	for method in METHODS:
		_check(ds.has_method(method), "method %s" % method)
	for constant_name in CONSTANTS:
		if _check(ClassDB.class_has_integer_constant(SINGLETON, constant_name), "constant %s" % constant_name):
			var value := ClassDB.class_get_integer_constant(SINGLETON, constant_name)
			_check(value == CONSTANTS[constant_name], "value of %s" % constant_name)
	for signal_name in [&"device_connected", &"device_disconnected"]:
		if _check(ds.has_signal(signal_name), "signal %s" % signal_name):
			ds.connect(signal_name, _on_device_event)

	if _failures > 0:
		_finish()
		return

	ds.call(&"flush")
	ds.call(&"reset")
	ds.call(&"reset_all")
	ds.call(&"poll")
	var backend: Dictionary = ds.call(&"get_backend_diagnostics")
	_check(backend.get("backend") == "null", "headless selects the null backend")
	_check(ds.call(&"get_device_count") == 0, "headless device count is zero")
	_check(ds.call(&"get_device_ids") == PackedInt32Array(), "headless device ID list is empty")
	_check(not ds.call(&"is_device_connected"), "default device is disconnected")
	_check(not ds.call(&"is_touch_active"), "default finger is inactive")
	_check(ds.call(&"get_touch_position") == Vector2.ZERO, "default touch position is zero")

	for id in [0, -1, 16, INT64_MAX]:
		_check_inactive_device_queries(ds, id)
		_exercise_outputs(ds, id)
	_exercise_invalid_values(ds)
	ds.call(&"set_background_input", false)
	ds.call(&"flush")
	ds.call(&"reset_all")
	ds.call(&"poll")
	_check(ds.call(&"get_device_count") == 0, "device count stays zero after output calls")
	_check(ds.call(&"get_backend_diagnostics").get("backend") == "null", "backend stays null")
	_check(_device_events == 0, "headless emits no device events")
	await _check_poller_runs_while_paused()
	_finish()


func _check_poller_runs_while_paused() -> void:
	var poller_script: GDScript = load("res://addons/godot_dualsense/dualsense_poller.gd")
	var poller: Node = poller_script.new()
	var fake := CountingSingleton.new()
	poller.set(&"_ds", fake)
	root.add_child(poller)
	paused = true
	_check(poller.process_mode == Node.PROCESS_MODE_ALWAYS, "poller uses PROCESS_MODE_ALWAYS")
	_check(poller.can_process(), "poller stays active when SceneTree is paused")
	await process_frame
	await process_frame
	await process_frame
	_check(fake.polls >= 2, "poller calls poll() while paused")
	_check(fake.flushes >= 2, "poller flushes while paused")
	paused = false
	root.remove_child(poller)
	poller.free()
	fake.free()


func _check_inactive_device_queries(ds: Object, id: int) -> void:
	_check(not ds.call(&"is_device_connected", id), "device %d is disconnected" % id)
	_check(ds.call(&"get_device_name", id) == "", "device %d name defaults to empty" % id)
	_check(ds.call(&"get_product_id", id) == 0, "device %d product ID defaults to zero" % id)
	_check(ds.call(&"get_player_index", id) == -1, "device %d player index is unknown" % id)
	_check(ds.call(&"get_transport", id) == 0, "device %d transport is None" % id)
	_check(ds.call(&"get_battery_level", id) == -1.0, "device %d battery level is unknown" % id)
	_check(ds.call(&"get_battery_state", id) == 0, "device %d battery state is unknown" % id)
	_check(not ds.call(&"is_touch_active", 0, id), "device %d finger 0 is inactive" % id)
	_check(ds.call(&"get_touch_position", 1, id) == Vector2.ZERO, "device %d finger 1 is zero" % id)
	_check(not ds.call(&"is_touchpad_pressed", id), "device %d touchpad is released" % id)
	_check(not ds.call(&"is_mute_pressed", id), "device %d mute button is released" % id)
	_check(ds.call(&"get_accelerometer", id) == Vector3.ZERO, "device %d accelerometer is zero" % id)
	_check(ds.call(&"get_gyroscope", id) == Vector3.ZERO, "device %d gyroscope is zero" % id)
	_check(ds.call(&"get_diagnostics", id) is Dictionary, "device %d diagnostics return a dictionary" % id)


func _exercise_outputs(ds: Object, id: int) -> void:
	ds.call(&"set_trigger_off", 0, id)
	ds.call(&"set_trigger_feedback", 0, NAN, INF, id)
	ds.call(&"set_trigger_weapon", 1, -INF, INF, NAN, id)
	ds.call(&"set_trigger_vibration", 0, INF, NAN, -INF, id)
	ds.call(&"set_trigger_slope", 1, -INF, NAN, INF, NAN, id)
	ds.call(&"play_haptic", 0, NAN, -INF, INF, id)
	ds.call(&"set_rumble", INF, NAN, -INF, id)
	ds.call(&"set_lightbar", Color(NAN, INF, -INF), id)
	ds.call(&"set_player_leds", 31, id)
	ds.call(&"set_player_led_count", 5, id)
	ds.call(&"set_mic_led", 2, id)
	ds.call(&"set_output_route", 1, id)
	ds.call(&"reset", id)


func _exercise_invalid_values(ds: Object) -> void:
	for invalid in [-1, 5, INT64_MAX]:
		ds.call(&"set_trigger_off", invalid)
		ds.call(&"set_trigger_feedback", invalid, 0.2, 0.5)
		ds.call(&"set_trigger_weapon", invalid, 0.2, 0.7, 0.5)
		ds.call(&"set_trigger_vibration", invalid, 0.2, 0.5, 0.4)
		ds.call(&"set_trigger_slope", invalid, 0.2, 0.7, 0.3, 0.5)
		ds.call(&"play_haptic", invalid, 0.5, 0.4)
		ds.call(&"set_mic_led", invalid)
		ds.call(&"set_output_route", invalid)
		_check(not ds.call(&"is_touch_active", invalid), "finger %d is inactive" % invalid)
		_check(ds.call(&"get_touch_position", invalid) == Vector2.ZERO, "finger %d is zero" % invalid)
	for invalid in [-1, 32, INT64_MAX]:
		ds.call(&"set_player_leds", invalid)
		ds.call(&"set_player_led_count", invalid)
	for duration in [NAN, INF, -INF, 1.0e300]:
		ds.call(&"play_haptic", 0, 0.5, 0.4, duration)
		ds.call(&"set_rumble", 0.4, 0.5, duration)


func _on_device_event(_id: int) -> void:
	_device_events += 1


func _check(condition: bool, description: String) -> bool:
	_checks += 1
	if not condition:
		_failures += 1
		printerr("FAIL: ", description)
	return condition


func _finish() -> void:
	if _failures == 0:
		print("PASS: %d checks" % _checks)
	else:
		printerr("%d of %d checks failed" % [_failures, _checks])
	quit(0 if _failures == 0 else 1)
