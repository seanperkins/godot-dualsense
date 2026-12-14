extends Control

const TRIGGER_METHODS := [
	&"set_trigger_off", &"set_trigger_feedback", &"set_trigger_weapon",
	&"set_trigger_vibration", &"set_trigger_slope",
]
const TRANSPORT_NAMES := ["None", "USB", "Bluetooth", "Unknown"]
const BATTERY_NAMES := ["Unknown", "Discharging", "Charging", "Full"]
const FINGER_COLORS := [Color(0.40, 0.85, 1.0), Color(1.0, 0.68, 0.43)]

var _ds: Object
var _device_id := -1
var _telemetry: Label
var _touchpad: Control
var _diagnostics: TextEdit
var _route: OptionButton
var _fingers := [Vector2.ZERO, Vector2.ZERO]
var _active_fingers := [false, false]
var _touchpad_pressed := false
var _readout_elapsed := 0.0

@onready var _devices: OptionButton = %Device
@onready var _outputs: VBoxContainer = %Outputs
@onready var _readouts: VBoxContainer = %Readouts
@onready var _status: Label = %Status
@onready var _reset: Button = %Reset


func _ready() -> void:
	_build_output_controls()
	_build_readouts()
	_devices.item_selected.connect(_select_device)
	_reset.pressed.connect(_reset_outputs)
	if Engine.has_singleton(&"DualSense"):
		_ds = Engine.get_singleton(&"DualSense")
		_ds.connect(&"device_connected", _on_devices_changed)
		_ds.connect(&"device_disconnected", _on_devices_changed)
	_refresh_devices()
	_update_readouts()


func _process(delta: float) -> void:
	if _ds == null:
		return
	_ds.call(&"poll")
	_ds.call(&"flush")
	_update_touchpad()
	_readout_elapsed += delta
	if _readout_elapsed >= 0.15:
		_readout_elapsed = 0.0
		_update_readouts()


func _notification(what: int) -> void:
	if what == NOTIFICATION_WM_CLOSE_REQUEST and _ds != null:
		_ds.call(&"reset_all")


func _build_output_controls() -> void:
	var triggers := _card(_outputs, "Adaptive triggers")
	var side := _options(_row(triggers, "Trigger"), ["Left (L2)", "Right (R2)"])
	var mode := _options(_row(triggers, "Effect"), ["Off", "Feedback", "Weapon", "Vibration", "Slope"])
	var start_row := _row(triggers, "Start position")
	var start := _number(start_row, 0.25)
	var end_row := _row(triggers, "End position")
	var end := _number(end_row, 0.75)
	var strength_row := _row(triggers, "Strength / amplitude")
	var strength := _number(strength_row, 0.55)
	var end_strength_row := _row(triggers, "End strength")
	var end_strength := _number(end_strength_row, 0.9)
	var frequency_row := _row(triggers, "Frequency (normalized)")
	var frequency := _number(frequency_row, 0.25)
	var show_parameters := func(index: int) -> void:
		start_row.visible = index != 0
		end_row.visible = index == 2 or index == 4
		strength_row.visible = index != 0
		end_strength_row.visible = index == 4
		frequency_row.visible = index == 3
	mode.item_selected.connect(show_parameters)
	show_parameters.call(mode.selected)
	_button(triggers, "Apply trigger effect", func() -> void:
		var arguments := [[side.selected],
			[side.selected, start.value, strength.value],
			[side.selected, start.value, end.value, strength.value],
			[side.selected, start.value, strength.value, frequency.value],
			[side.selected, start.value, end.value, strength.value, end_strength.value],
		]
		_send(TRIGGER_METHODS[mode.selected], arguments[mode.selected])
	)

	var haptics := _card(_outputs, "Haptics and rumble")
	var locality := _options(_row(haptics, "Locality"), [
		"Both handles", "Left handle", "Right handle", "Left trigger", "Right trigger",
	])
	var intensity := _number(_row(haptics, "Intensity"), 0.6)
	var sharpness := _number(_row(haptics, "Sharpness"), 0.5)
	var duration := _number(_row(haptics, "Haptic duration (s)"), 0.2, 5.0)
	_button(haptics, "Play haptic", func() -> void:
		_send(&"play_haptic", [locality.selected, intensity.value, sharpness.value, duration.value])
	)
	var weak := _number(_row(haptics, "Weak motor"), 0.2)
	var strong := _number(_row(haptics, "Strong motor"), 0.5)
	var rumble_duration := _number(_row(haptics, "Rumble duration (s)"), 0.5, 10.0)
	var rumble_actions := HBoxContainer.new()
	haptics.add_child(rumble_actions)
	_button(rumble_actions, "Start rumble", func() -> void:
		_send(&"set_rumble", [weak.value, strong.value, rumble_duration.value])
	)
	_button(rumble_actions, "Stop rumble", func() -> void: _send(&"set_rumble", [0.0, 0.0, 0.0]))

	var lights := _card(_outputs, "Lights and output route")
	var color := ColorPickerButton.new()
	color.custom_minimum_size.x = 136
	color.color = Color.CORNFLOWER_BLUE
	color.edit_alpha = false
	_row(lights, "Lightbar").add_child(color)
	var leds := _options(_row(lights, "Player LED count"), ["0", "1", "2", "3", "4", "5"])
	var mic := _options(_row(lights, "Mic LED"), ["Off", "On", "Pulse"])
	_route = _options(_row(lights, "Output route"), ["Auto", "Raw HID", "Both (diagnostic)"])
	_route.item_selected.connect(func(index: int) -> void: _send(&"set_output_route", [index]))
	_button(lights, "Apply lights", func() -> void:
		_send(&"set_lightbar", [color.color])
		_send(&"set_player_led_count", [leds.selected])
		_send(&"set_mic_led", [mic.selected])
	)
	var mask_row := _row(lights, "Player LED mask (0–31)")
	var mask := _number(mask_row, 0.0, 31.0)
	mask.step = 1.0
	_button(lights, "Apply LED mask", func() -> void: _send(&"set_player_leds", [int(mask.value)]))


func _build_readouts() -> void:
	var input := _card(_readouts, "Live input")
	_telemetry = Label.new()
	input.add_child(_telemetry)
	_row(input, "Touchpad · 1 cyan / 2 orange")
	_touchpad = Control.new()
	_touchpad.custom_minimum_size.y = 170
	_touchpad.draw.connect(_draw_touchpad)
	input.add_child(_touchpad)

	var diagnostics := _card(_readouts, "Diagnostics")
	_diagnostics = TextEdit.new()
	_diagnostics.custom_minimum_size.y = 330
	_diagnostics.editable = false
	_diagnostics.wrap_mode = TextEdit.LINE_WRAPPING_BOUNDARY
	diagnostics.add_child(_diagnostics)


func _card(parent: Container, title: String) -> VBoxContainer:
	var panel := PanelContainer.new()
	parent.add_child(panel)
	var body := VBoxContainer.new()
	body.add_theme_constant_override(&"separation", 6)
	panel.add_child(body)
	var heading := Label.new()
	heading.text = title
	heading.add_theme_font_size_override(&"font_size", 20)
	heading.add_theme_color_override(&"font_color", Color(0.74, 0.85, 0.99))
	body.add_child(heading)
	return body


func _row(parent: Container, caption: String) -> HBoxContainer:
	var row := HBoxContainer.new()
	var label := Label.new()
	label.text = caption
	label.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	row.add_child(label)
	parent.add_child(row)
	return row


func _options(parent: Container, choices: PackedStringArray) -> OptionButton:
	var options := OptionButton.new()
	options.custom_minimum_size.x = 136
	for choice in choices:
		options.add_item(choice)
	parent.add_child(options)
	return options


func _number(parent: Container, value: float, maximum := 1.0) -> SpinBox:
	var input := SpinBox.new()
	input.custom_minimum_size.x = 136
	input.max_value = maximum
	input.step = 0.01
	input.value = value
	parent.add_child(input)
	return input


func _button(parent: Container, caption: String, action: Callable) -> void:
	var button := Button.new()
	button.text = caption
	button.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	button.pressed.connect(action)
	parent.add_child(button)


func _on_devices_changed(_id: int) -> void:
	_refresh_devices()


func _refresh_devices() -> void:
	_devices.clear()
	if _ds != null:
		var ids: PackedInt32Array = _ds.call(&"get_device_ids")
		for id in ids:
			var device_name: String = _ds.call(&"get_device_name", id)
			_devices.add_item("%s · %d" % [device_name, id], id)
	if _devices.item_count > 0:
		var previous := _devices.get_item_index(_device_id) if _device_id >= 0 else -1
		_select_device(maxi(previous, 0))
	else:
		_device_id = -1
		_devices.add_item("No controller")
		_devices.disabled = true
		_outputs.hide()
		_reset.disabled = true
		_status.text = ("DualSense extension unavailable. Run scripts/build.sh or install a release."
			if _ds == null else "Connect a DualSense or DualSense Edge via USB or Bluetooth.")


func _select_device(index: int) -> void:
	_devices.select(index)
	_devices.disabled = false
	_device_id = _devices.get_item_id(index)
	var details: Dictionary = _ds.call(&"get_diagnostics", _device_id)
	var route: Variant = details.get("route", 0)
	if route is int and route >= 0 and route < _route.item_count:
		_route.select(route)
	_outputs.show()
	_reset.disabled = false
	_status.text = "Output controls target %s." % _devices.get_item_text(index)
	_update_touchpad()
	_update_readouts()


func _send(method: StringName, arguments: Array) -> void:
	if _device_id < 0:
		return
	arguments.append(_device_id)
	_ds.callv(method, arguments)
	_ds.call(&"flush")


func _reset_outputs() -> void:
	_send(&"reset", [])


func _update_touchpad() -> void:
	_touchpad_pressed = _device_id >= 0 and _ds.call(&"is_touchpad_pressed", _device_id)
	for finger in _fingers.size():
		_active_fingers[finger] = _device_id >= 0 and _ds.call(&"is_touch_active", finger, _device_id)
		if _active_fingers[finger]:
			_fingers[finger] = _ds.call(&"get_touch_position", finger, _device_id)
	_touchpad.queue_redraw()


func _draw_touchpad() -> void:
	var bounds := Rect2(Vector2(10, 10), _touchpad.size - Vector2(20, 20))
	var fill := Color(0.16, 0.26, 0.37) if _touchpad_pressed else Color(0.05, 0.075, 0.11)
	_touchpad.draw_rect(bounds, fill)
	var grid := Color(0.29, 0.39, 0.53)
	var center := bounds.get_center()
	_touchpad.draw_rect(bounds, grid, false, 1.0)
	_touchpad.draw_line(Vector2(bounds.position.x, center.y), Vector2(bounds.end.x, center.y), grid)
	_touchpad.draw_line(Vector2(center.x, bounds.position.y), Vector2(center.x, bounds.end.y), grid)
	for finger in _fingers.size():
		if _active_fingers[finger]:
			var position: Vector2 = _fingers[finger]
			var uv := Vector2((position.x + 1.0) / 2.0, (1.0 - position.y) / 2.0)
			_touchpad.draw_circle(bounds.position + uv * bounds.size, 6.0, FINGER_COLORS[finger])


func _update_readouts() -> void:
	if _ds == null:
		_telemetry.text = "Input readings will appear when the extension is available."
		_diagnostics.text = "No engine singleton."
		return
	var backend: Dictionary = _ds.call(&"get_backend_diagnostics")
	var sections := "Backend\n" + JSON.stringify(backend, "  ", true)
	if _device_id >= 0:
		var transport: int = _ds.call(&"get_transport", _device_id)
		var battery: float = _ds.call(&"get_battery_level", _device_id)
		var battery_state: int = _ds.call(&"get_battery_state", _device_id)
		var charge := "%d%%" % roundi(battery * 100.0) if battery >= 0.0 else "Unknown"
		var acceleration: Vector3 = _ds.call(&"get_accelerometer", _device_id)
		var gyro: Vector3 = _ds.call(&"get_gyroscope", _device_id)
		var muted: bool = _ds.call(&"is_mute_pressed", _device_id)
		_telemetry.text = "\n".join([
			"Transport     %s" % TRANSPORT_NAMES[transport],
			"Battery          %s · %s" % [charge, BATTERY_NAMES[battery_state]],
			"Accel (g)       %s" % _xyz(acceleration),
			"Gyro (rad/s)  %s" % _xyz(gyro),
			"Touchpad      %s" % ("Pressed" if _touchpad_pressed else "Released"),
			"Mute button   %s" % ("Pressed" if muted else "Released"),
		])
		sections += "\n\nController %d\n%s" % [
			_device_id, JSON.stringify(_ds.call(&"get_diagnostics", _device_id), "  ", true),
		]
	else:
		_telemetry.text = "No controller connected."
	if _diagnostics.text != sections:
		var scroll := _diagnostics.scroll_vertical
		_diagnostics.text = sections
		_diagnostics.scroll_vertical = scroll


func _xyz(value: Vector3) -> String:
	return "%+.2f  %+.2f  %+.2f" % [value.x, value.y, value.z]
