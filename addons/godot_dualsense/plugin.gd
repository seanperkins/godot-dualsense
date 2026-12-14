@tool
extends EditorPlugin

const AUTOLOAD_NAME := "DualSensePoller"
const POLLER_PATH := "res://addons/godot_dualsense/dualsense_poller.gd"


func _enable_plugin() -> void:
	add_autoload_singleton(AUTOLOAD_NAME, POLLER_PATH)


func _disable_plugin() -> void:
	remove_autoload_singleton(AUTOLOAD_NAME)
