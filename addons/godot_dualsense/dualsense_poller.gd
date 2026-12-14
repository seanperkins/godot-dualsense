extends Node

var _ds: Object


func _ready() -> void:
	process_mode = Node.PROCESS_MODE_ALWAYS
	process_priority = -100
	if _ds == null and Engine.has_singleton(&"DualSense"):
		_ds = Engine.get_singleton(&"DualSense")
	set_process(_ds != null)


func _process(_delta: float) -> void:
	_ds.call(&"poll")
	call_deferred(&"_flush")


func _flush() -> void:
	_ds.call(&"flush")


func _notification(what: int) -> void:
	if what == NOTIFICATION_WM_CLOSE_REQUEST and _ds != null:
		_ds.call(&"reset_all")
