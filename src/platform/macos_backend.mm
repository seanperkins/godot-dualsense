#include "platform_backend.h"

#include "core/hid_protocol.h"

#import <CoreHaptics/CoreHaptics.h>
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/hid/IOHIDUsageTables.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace godot_dualsense::platform {
using namespace core;

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct IOHidManagerHolder {
    IOHIDManagerRef manager = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);

    ~IOHidManagerHolder() {
        if (manager) {
            IOHIDManagerClose(manager, kIOHIDOptionsTypeNone);
            CFRelease(manager);
        }
    }
};

struct IOHidHandle {
    const IOHIDDeviceRef device;
    Transport transport = Transport::Unknown;
    uint16_t product_id = kProductIdDualSense;
    uint8_t sequence = 0;
    uint64_t paired_generation = 0;
    std::atomic<bool> lightbar_init_done{false};
    std::atomic<uint64_t> raw_sends{0};
    std::atomic<bool> write_failed{false};

    explicit IOHidHandle(IOHIDDeviceRef device) : device(device) { CFRetain(device); }
    ~IOHidHandle() { CFRelease(device); }
};

struct MacWriterState {
    std::shared_ptr<IOHidManagerHolder> holder;
    std::shared_ptr<IOHidHandle> paired;
    std::mutex mutex;
    std::condition_variable changed;
    PendingWriteSlot pending;
    OutputRoute current_route = OutputRoute::Auto;
    std::atomic<uint64_t> topology_revision{0};
    uint64_t paired_revision = 0;
    bool stop_requested = false;
    bool exited = false;

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] {
                return stop_requested || pending.pending_dirty != 0 || pending.pending_lightbar_init;
            });
            const auto device = paired;
            const auto revision = paired_revision;
            auto output = std::exchange(pending, {});
            const bool stopping = stop_requested;
            lock.unlock();

            if (device && revision == topology_revision.load()) {
                if (output.pending_lightbar_init && !device->lightbar_init_done.load()) {
                    device->lightbar_init_done = send(*device, build_lightbar_init_common());
                    if (!device->lightbar_init_done.load()) {
                        output.pending_dirty &= ~DIRTY_LIGHTBAR;
                    }
                    std::lock_guard relock(mutex);
                    output.prune_for_route(macos_raw_hid_mask(current_route), false);
                    output.pending_dirty &= ~pending.pending_dirty;
                    if (!stopping && stop_requested) {
                        output.pending_dirty = 0;
                    }
                }
                if (output.pending_dirty != 0 && revision == topology_revision.load()) {
                    send(*device, build_common_output(output.pending_state, output.pending_dirty));
                }
            }
            if (stopping) {
                break;
            }
        }
        {
            std::lock_guard lock(mutex);
            exited = true;
        }
        changed.notify_all();
    }

private:
    static bool send(IOHidHandle &handle, const CommonReport &common) {
        IOReturn status;
        if (handle.transport == Transport::Bluetooth) {
            const auto report = build_bt_output(common, handle.sequence);
            handle.sequence = (handle.sequence + 1) & 0x0F;
            status = IOHIDDeviceSetReport(handle.device, kIOHIDReportTypeOutput, report[0],
                                          report.data(), report.size());
        } else {
            const auto report = build_usb_output(common);
            status = IOHIDDeviceSetReport(handle.device, kIOHIDReportTypeOutput, report[0],
                                          report.data(), report.size());
        }
        if (status != kIOReturnSuccess) {
            handle.write_failed = true;
            return false;
        }
        ++handle.raw_sends;
        return true;
    }
};

struct HidEvent {
    IOHIDDeviceRef device;
    bool attached;
};

struct ControllerEvents {
    std::vector<GCController *> disconnected;
};

struct HapticEngine {
    CHHapticEngine *engine = nil;
    std::shared_ptr<std::atomic<bool>> engine_needs_restart = std::make_shared<std::atomic<bool>>(true);
};

struct OneShot {
    id<CHHapticPatternPlayer> player;
    Clock::time_point ends_at;
};

struct MacDevice {
    GCController *controller = nil;
    uint64_t generation = 0;
    OutputRoute route = OutputRoute::Auto;
    std::array<HapticEngine, 5> haptic_engines;
    std::array<id<CHHapticAdvancedPatternPlayer>, 2> rumble_players{};
    RumbleState applied_rumble;
    std::array<bool, 2> rumble_failed{};
    std::array<bool, 2> rumble_channel_restart{};
    std::optional<Clock::time_point> rumble_retry_at;
    std::vector<OneShot> one_shots;
    uint64_t haptics_played = 0;
    std::string last_haptic_error;
};

GCHapticsLocality native_locality(HapticLocality locality) {
    switch (locality) {
        case HapticLocality::Handles: return GCHapticsLocalityHandles;
        case HapticLocality::Left: return GCHapticsLocalityLeftHandle;
        case HapticLocality::Right: return GCHapticsLocalityRightHandle;
        case HapticLocality::LeftTrigger: return GCHapticsLocalityLeftTrigger;
        case HapticLocality::RightTrigger: return GCHapticsLocalityRightTrigger;
    }
    return GCHapticsLocalityDefault;
}

void record_error(MacDevice &device, NSError *error) {
    if (error) {
        device.last_haptic_error = std::string(error.domain.UTF8String) + ":" + std::to_string(error.code);
    }
}

HapticEngine &engine_slot(MacDevice &device, HapticLocality locality) {
    return device.haptic_engines[static_cast<std::size_t>(locality)];
}

CHHapticEngine *start_engine(MacDevice &device, HapticLocality locality) {
    auto &entry = engine_slot(device, locality);
    if (!entry.engine) {
        entry.engine = [device.controller.haptics createEngineWithLocality:native_locality(locality)];
        if (!entry.engine) {
            return nil;
        }
        const auto restart = entry.engine_needs_restart;
        entry.engine.stoppedHandler = ^(CHHapticEngineStoppedReason) { restart->store(true); };
        entry.engine.resetHandler = ^{ restart->store(true); };
    }
    if (entry.engine_needs_restart->exchange(false)) {
        if (locality == HapticLocality::Left && device.rumble_players[0]) {
            device.rumble_channel_restart[0] = true;
        } else if (locality == HapticLocality::Right && device.rumble_players[1]) {
            device.rumble_channel_restart[1] = true;
        }
        NSError *error = nil;
        if (![entry.engine startAndReturnError:&error]) {
            entry.engine_needs_restart->store(true);
            record_error(device, error);
            return nil;
        }
    }
    return entry.engine;
}

CHHapticPattern *make_pattern(double intensity, double sharpness, double duration, NSError **error) {
    NSArray *params = @[
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:intensity],
        [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticSharpness value:sharpness],
    ];
    CHHapticEvent *event = duration > 0
        ? [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:params
                                     relativeTime:0 duration:duration]
        : [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticTransient parameters:params relativeTime:0];
    return [[CHHapticPattern alloc] initWithEvents:@[event] parameters:@[] error:error];
}

void stop_rumble_channel(MacDevice &device, int index) {
    [device.rumble_players[index] stopAtTime:CHHapticTimeImmediate error:nil];
    device.rumble_players[index] = nil;
    if (index == 0) {
        device.applied_rumble.strong = 0.0;
    } else {
        device.applied_rumble.weak = 0.0;
    }
    device.rumble_failed[index] = false;
    device.rumble_channel_restart[index] = false;
}

void stop_rumble(MacDevice &device) {
    stop_rumble_channel(device, 0);
    stop_rumble_channel(device, 1);
    device.rumble_retry_at.reset();
}

void stop_all_players(MacDevice &device) {
    stop_rumble(device);
    for (const auto &effect : device.one_shots) {
        [effect.player stopAtTime:CHHapticTimeImmediate error:nil];
    }
    device.one_shots.clear();
}

void stop_engines(MacDevice &device) {
    for (auto &entry : device.haptic_engines) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnonnull"
        // CoreHaptics declares these properties nonnull, but the setters accept nil.
        entry.engine.stoppedHandler = nil;
        entry.engine.resetHandler = nil;
#pragma clang diagnostic pop
    }
    stop_all_players(device);
    for (auto &entry : device.haptic_engines) {
        [entry.engine stopWithCompletionHandler:nil];
        entry.engine = nil;
    }
}

bool channel_needs_restart(MacDevice &device, int index) {
    const auto locality = index == 0 ? HapticLocality::Left : HapticLocality::Right;
    return device.rumble_channel_restart[index] ||
           (device.rumble_players[index] && engine_slot(device, locality).engine_needs_restart->load());
}

bool needs_rumble_restart(MacDevice &device) {
    return channel_needs_restart(device, 0) || channel_needs_restart(device, 1);
}

bool start_rumble_player(MacDevice &device, int index, HapticLocality locality, double strength, double sharpness) {
    if (strength <= 0) {
        return true;
    }
    CHHapticEngine *engine = start_engine(device, locality);
    if (!engine) {
        return false;
    }
    NSError *error = nil;
    CHHapticPattern *pattern = make_pattern(strength, sharpness, 1.0, &error);
    id<CHHapticAdvancedPatternPlayer> player = pattern ? [engine createAdvancedPlayerWithPattern:pattern error:&error] : nil;
    if (!player) {
        record_error(device, error);
        return false;
    }
    player.loopEnabled = YES;
    player.loopEnd = 1.0;
    if (![player startAtTime:CHHapticTimeImmediate error:&error]) {
        record_error(device, error);
        return false;
    }
    device.rumble_players[index] = player;
    return true;
}

void set_rumble(MacDevice &device, RumbleState rumble) {
    const bool update_left = (rumble.strong != device.applied_rumble.strong) || device.rumble_failed[0] ||
                             channel_needs_restart(device, 0);
    const bool update_right = (rumble.weak != device.applied_rumble.weak) || device.rumble_failed[1] ||
                              channel_needs_restart(device, 1);
    if (!update_left && !update_right) {
        return;
    }
    if (update_left) {
        stop_rumble_channel(device, 0);
        const bool ok = start_rumble_player(device, 0, HapticLocality::Left, rumble.strong, 0.15);
        device.applied_rumble.strong = ok ? rumble.strong : 0.0;
        device.rumble_failed[0] = !ok;
    }
    if (update_right) {
        stop_rumble_channel(device, 1);
        const bool ok = start_rumble_player(device, 1, HapticLocality::Right, rumble.weak, 0.85);
        device.applied_rumble.weak = ok ? rumble.weak : 0.0;
        device.rumble_failed[1] = !ok;
    }
    if (device.rumble_failed[0] || device.rumble_failed[1]) {
        device.rumble_retry_at = Clock::now() + 250ms;
    } else {
        device.rumble_retry_at.reset();
    }
}

void set_trigger(GCDualSenseAdaptiveTrigger *trigger, const TriggerEffect &effect) {
    switch (effect.mode) {
        case TriggerMode::Off:
            [trigger setModeOff];
            break;
        case TriggerMode::Feedback:
            [trigger setModeFeedbackWithStartPosition:effect.start resistiveStrength:effect.strength];
            break;
        case TriggerMode::Weapon: {
            const auto [s, e] = normalize_range(effect.start, effect.end);
            [trigger setModeWeaponWithStartPosition:s endPosition:e resistiveStrength:effect.strength];
            break;
        }
        case TriggerMode::Vibration:
            [trigger setModeVibrationWithStartPosition:effect.start amplitude:effect.strength frequency:effect.frequency];
            break;
        case TriggerMode::Slope: {
            const auto [s, e] = normalize_range(effect.start, effect.end);
            [trigger setModeSlopeFeedbackWithStartPosition:s endPosition:e
                                            startStrength:effect.strength endStrength:effect.end_strength];
            break;
        }
    }
}

InputState read_input(GCController *controller) {
    InputState result;
    GCDualSenseGamepad *gamepad = (GCDualSenseGamepad *)controller.extendedGamepad;
    GCControllerDirectionPad *touches[] = {gamepad.touchpadPrimary, gamepad.touchpadSecondary};
    for (std::size_t i = 0; i < result.touch.size(); ++i) {
        const Vec2 position{touches[i].xAxis.value, touches[i].yAxis.value};
        result.touch[i] = {position.x != 0 || position.y != 0, position};
    }
    result.touchpad_pressed = gamepad.touchpadButton.isPressed;
    if (GCMotion *motion = controller.motion) {
        const bool has_gravity_and_user = motion.hasGravityAndUserAcceleration;
        Vec3 gravity, user, total;
        if (has_gravity_and_user) {
            const auto g = motion.gravity;
            const auto u = motion.userAcceleration;
            gravity = {g.x, g.y, g.z};
            user = {u.x, u.y, u.z};
        } else {
            const auto a = motion.acceleration;
            total = {a.x, a.y, a.z};
        }
        result.accelerometer = gcmotion_accel_to_canonical(has_gravity_and_user, gravity, user, total);
        const auto rate = motion.rotationRate;
        result.gyroscope = {rate.x, rate.y, rate.z};
    }
    if (GCDeviceBattery *battery = controller.battery) {
        const float level = battery.batteryLevel;
        result.battery_level = level >= 0 ? sanitize_unit(level) : -1.0;
        switch (battery.batteryState) {
            case GCDeviceBatteryStateDischarging: result.battery_state = BatteryState::Discharging; break;
            case GCDeviceBatteryStateCharging: result.battery_state = BatteryState::Charging; break;
            case GCDeviceBatteryStateFull: result.battery_state = BatteryState::Full; break;
            case GCDeviceBatteryStateUnknown: break;
        }
    }
    return result;
}

bool is_dualsense(GCController *controller) {
    return [controller.extendedGamepad isKindOfClass:[GCDualSenseGamepad class]];
}

uint16_t controller_product_id(GCController *controller) {
    return [controller.productCategory containsString:@"Edge"] || [controller.vendorName containsString:@"Edge"]
        ? kProductIdDualSenseEdge : kProductIdDualSense;
}

class MacOSBackend final : public DualSenseBackend {
public:
    explicit MacOSBackend(bool module_pinned) : module_pinned_(module_pinned) {}
    ~MacOSBackend() override { shutdown(); }

    void initialize() override {
        if (writer_) {
            return;
        }
        set_background_input(false);
        writer_ = std::make_shared<MacWriterState>();
        controller_events_ = std::make_shared<ControllerEvents>();
        observe_controllers();
        open_hid();
    }

    void shutdown() override {
        if (!writer_) {
            return;
        }
        {
            std::lock_guard lock(writer_->mutex);
            if (paired_slot_ >= 0 && writer_->paired_revision == writer_->topology_revision.load()) {
                writer_->pending.merge_dirty(macos_raw_hid_mask(devices_[paired_slot_]->route), {});
            }
            writer_->stop_requested = true;
        }
        writer_->changed.notify_all();
        if (thread_.joinable()) {
            const auto deadline = Clock::now() + 250ms;
            std::unique_lock lock(writer_->mutex);
            const bool exited = writer_->changed.wait_until(lock, deadline, [this] { return writer_->exited; });
            lock.unlock();
            if (!exited && module_pinned_) {
                thread_.detach();
            } else {
                thread_.join();
            }
        }

        NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
        [center removeObserver:connect_observer_];
        [center removeObserver:disconnect_observer_];
        connect_observer_ = nil;
        disconnect_observer_ = nil;
        controller_events_.reset();
        for (auto &device : devices_) {
            if (device) {
                stop_engines(*device);
                device.reset();
            }
        }
        if (hid_scheduled_) {
            IOHIDManagerRef manager = writer_->holder->manager;
            IOHIDManagerRegisterDeviceMatchingCallback(manager, nullptr, nullptr);
            IOHIDManagerRegisterDeviceRemovalCallback(manager, nullptr, nullptr);
            IOHIDManagerUnscheduleFromRunLoop(manager, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
            hid_scheduled_ = false;
        }
        for (const auto &event : hid_events_) {
            CFRelease(event.device);
        }
        hid_events_.clear();
        hid_devices_.clear();
        writer_.reset();
    }

    void poll_backend(int64_t, std::vector<BackendDeviceSnapshot> &devices_out) override {
        drain_hid_events();
        sync_controllers();
        const bool raw_needs_sync = update_pairing();
        const auto now = Clock::now();
        devices_out.clear();
        for (int slot = 0; slot < kMaxDevices; ++slot) {
            if (auto &device = devices_[slot]) {
                device->one_shots.erase(
                    std::remove_if(device->one_shots.begin(), device->one_shots.end(),
                                   [now](const auto &shot) { return now >= shot.ends_at; }),
                    device->one_shots.end());
                if (device->rumble_retry_at && now >= *device->rumble_retry_at) {
                    device->rumble_retry_at.reset();
                    device->rumble_channel_restart[0] |= device->rumble_failed[0];
                    device->rumble_channel_restart[1] |= device->rumble_failed[1];
                }
                const bool rumble_sync = needs_rumble_restart(*device);
                const auto *hid = slot == paired_slot_ ? writer_->paired.get() : nullptr;
                devices_out.push_back({slot, device->generation,
                                       hid ? hid->product_id : controller_product_id(device->controller),
                                       static_cast<int>(device->controller.playerIndex),
                                       hid ? hid->transport : Transport::Unknown, read_input(device->controller),
                                       rumble_sync || (hid && raw_needs_sync)});
            }
        }
    }

    MacDevice *find_device(int slot) {
        if (slot < 0 || slot >= kMaxDevices || !devices_[slot]) {
            return nullptr;
        }
        return &*devices_[slot];
    }

    const MacDevice *find_device(int slot) const {
        if (slot < 0 || slot >= kMaxDevices || !devices_[slot]) {
            return nullptr;
        }
        return &*devices_[slot];
    }

    void apply_output(int slot, const OutputState &state, uint32_t dirty, OutputRoute route, bool) override {
        auto *found = find_device(slot);
        if (!found) {
            return;
        }
        auto &device = *found;
        device.route = route;
        if (route != OutputRoute::RawHid) {
            GCDualSenseGamepad *gamepad = (GCDualSenseGamepad *)device.controller.extendedGamepad;
            if (dirty & DIRTY_LEFT_TRIGGER) {
                set_trigger(gamepad.leftTrigger, state.left_trigger);
            }
            if (dirty & DIRTY_RIGHT_TRIGGER) {
                set_trigger(gamepad.rightTrigger, state.right_trigger);
            }
            if (dirty & DIRTY_LIGHTBAR) {
                device.controller.light.color = [[GCColor alloc] initWithRed:state.lightbar.r
                                                                      green:state.lightbar.g blue:state.lightbar.b];
            }
            if (dirty & DIRTY_RUMBLE) {
                set_rumble(device, state.rumble);
            }
        }
        queue_write(slot, state, dirty & macos_raw_hid_mask(route), route == OutputRoute::RawHid);
    }

    bool uses_hid_rumble(int, OutputRoute route) const override { return route == OutputRoute::RawHid; }

    bool play_native_haptic(int slot, HapticLocality locality, double intensity, double sharpness,
                            double duration) override {
        auto *found = find_device(slot);
        if (!found || found->route == OutputRoute::RawHid) {
            return false;
        }
        auto &device = *found;
        CHHapticEngine *engine = start_engine(device, locality);
        if (!engine) {
            return false;
        }
        NSError *error = nil;
        CHHapticPattern *pattern = make_pattern(intensity, sharpness, duration, &error);
        id<CHHapticPatternPlayer> player = pattern ? [engine createPlayerWithPattern:pattern error:&error] : nil;
        if (![player startAtTime:CHHapticTimeImmediate error:&error]) {
            record_error(device, error);
            return false;
        }
        const auto length = std::chrono::duration<double>(std::max(pattern.duration, 0.1));
        device.one_shots.push_back({player, Clock::now() + std::chrono::duration_cast<Clock::duration>(length)});
        ++device.haptics_played;
        device.last_haptic_error.clear();
        return true;
    }

    void stop_haptics(int slot) override {
        if (auto *device = find_device(slot)) {
            stop_all_players(*device);
        }
    }

    void on_route_changing(int slot, OutputRoute old_route, OutputRoute new_route) override {
        auto *found = find_device(slot);
        if (!found) {
            return;
        }
        auto &device = *found;
        device.route = new_route;
        if (new_route == OutputRoute::RawHid) {
            stop_rumble(device);
        }
        if (slot != paired_slot_) {
            return;
        }
        std::lock_guard lock(writer_->mutex);
        if (writer_->paired_revision != writer_->topology_revision.load()) {
            return;
        }
        writer_->current_route = new_route;
        writer_->pending.prune_for_route(macos_raw_hid_mask(new_route), new_route == OutputRoute::RawHid);
        if (new_route == OutputRoute::RawHid && writer_->paired && !writer_->paired->lightbar_init_done.load()) {
            writer_->pending.pending_lightbar_init = true;
        }
        if (old_route == OutputRoute::RawHid && new_route != OutputRoute::RawHid) {
            writer_->pending.merge_dirty(DIRTY_RUMBLE, {});
        }
        if (writer_->pending.pending_dirty != 0 || writer_->pending.pending_lightbar_init) {
            writer_->changed.notify_one();
        }
    }

    void set_background_input(bool enabled) override {
        GCController.shouldMonitorBackgroundEvents = enabled ? YES : NO;
    }

    DeviceDiagnostics get_device_diagnostics(int slot) const override {
        const auto *found = find_device(slot);
        if (!found) {
            return {};
        }
        const auto &device = *found;
        DeviceDiagnostics result;
        result.backend = "macos";
        result.haptics_played = device.haptics_played;
        result.last_haptic_error = device.last_haptic_error;
        result.route = device.route;
        if (ambiguous_) {
            result.pairing_status = "ambiguous";
            result.hid_status = "disabled";
        } else if (slot == paired_slot_) {
            const auto &hid = *writer_->paired;
            result.pairing_status = "paired";
            result.hid_status = hid.write_failed.load() || retry_at_ ? "write_failed" : "ready";
            result.transport = hid.transport;
            result.raw_sends = hid.raw_sends.load();
        } else {
            result.pairing_status = "unpaired";
            result.hid_status = hid_error_.empty() ? "unavailable" : "open_failed";
        }
        return result;
    }

    BackendDiagnostics get_backend_diagnostics() const override {
        return {"macos", static_cast<bool>(writer_), 0, std::string{}, hid_error_};
    }

private:
    void observe_controllers() {
        const std::weak_ptr<MacWriterState> writer = writer_;
        const std::weak_ptr<ControllerEvents> events = controller_events_;
        NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
        NSOperationQueue *queue = NSOperationQueue.mainQueue;
        connect_observer_ = [center addObserverForName:GCControllerDidConnectNotification object:nil queue:queue
                                          usingBlock:^(NSNotification *note) {
            if (auto state = writer.lock(); state && is_dualsense(note.object)) {
                ++state->topology_revision;
            }
        }];
        disconnect_observer_ = [center addObserverForName:GCControllerDidDisconnectNotification object:nil queue:queue
                                             usingBlock:^(NSNotification *note) {
            if (auto pending = events.lock()) {
                pending->disconnected.push_back(note.object);
            }
            if (auto state = writer.lock()) {
                ++state->topology_revision;
            }
        }];
    }

    void open_hid() {
        writer_->holder = std::make_shared<IOHidManagerHolder>();
        IOHIDManagerRef manager = writer_->holder->manager;
        if (!manager) {
            hid_error_ = "IOHIDManagerCreate failed";
            return;
        }
        NSMutableArray *matches = [NSMutableArray array];
        for (auto product : {kProductIdDualSense, kProductIdDualSenseEdge}) {
            [matches addObject:@{
                @kIOHIDVendorIDKey: @(kVendorId), @kIOHIDProductIDKey: @(product),
                @kIOHIDDeviceUsagePageKey: @(kHIDPage_GenericDesktop), @kIOHIDDeviceUsageKey: @(kHIDUsage_GD_GamePad),
            }];
        }
        IOHIDManagerSetDeviceMatchingMultiple(manager, (__bridge CFArrayRef)matches);
        if (IOHIDManagerOpen(manager, kIOHIDOptionsTypeNone) != kIOReturnSuccess) {
            hid_error_ = "IOHIDManagerOpen failed";
            return;
        }
        try {
            thread_ = std::thread([state = writer_] { state->run(); });
        } catch (const std::system_error &) {
            hid_error_ = "HID writer could not start";
            return;
        }
        IOHIDManagerRegisterDeviceMatchingCallback(manager, &device_matched, this);
        IOHIDManagerRegisterDeviceRemovalCallback(manager, &device_removed, this);
        IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
        hid_scheduled_ = true;
    }

    static void device_matched(void *context, IOReturn result, void *, IOHIDDeviceRef device) {
        if (result == kIOReturnSuccess) {
            static_cast<MacOSBackend *>(context)->queue_hid_event(device, true);
        }
    }

    static void device_removed(void *context, IOReturn, void *, IOHIDDeviceRef device) {
        static_cast<MacOSBackend *>(context)->queue_hid_event(device, false);
    }

    void queue_hid_event(IOHIDDeviceRef device, bool attached) {
        ++writer_->topology_revision;
        std::lock_guard lock(hid_events_mutex_);
        hid_events_.push_back({device, attached});
        CFRetain(device);
    }

    void drain_hid_events() {
        std::vector<HidEvent> events;
        {
            std::lock_guard lock(hid_events_mutex_);
            events.swap(hid_events_);
        }
        for (const auto &event : events) {
            const auto it = std::find_if(hid_devices_.begin(), hid_devices_.end(), [&](const auto &handle) {
                return handle->device == event.device;
            });
            if (event.attached && it == hid_devices_.end()) {
                auto handle = std::make_shared<IOHidHandle>(event.device);
                NSString *transport = (__bridge NSString *)IOHIDDeviceGetProperty(event.device, CFSTR(kIOHIDTransportKey));
                if ([transport isEqualToString:@kIOHIDTransportBluetoothValue]) {
                    handle->transport = Transport::Bluetooth;
                } else if ([transport isEqualToString:@kIOHIDTransportUSBValue]) {
                    handle->transport = Transport::Usb;
                }
                NSNumber *product = (__bridge NSNumber *)IOHIDDeviceGetProperty(event.device, CFSTR(kIOHIDProductIDKey));
                handle->product_id = product.unsignedShortValue;
                hid_devices_.push_back(std::move(handle));
            } else if (!event.attached && it != hid_devices_.end()) {
                hid_devices_.erase(it);
            }
            CFRelease(event.device);
        }
    }

    void sync_controllers() {
        NSMutableArray<GCController *> *controllers = [NSMutableArray array];
        for (GCController *controller in GCController.controllers) {
            if (is_dualsense(controller)) {
                [controllers addObject:controller];
            }
        }
        controller_count_ = controllers.count;
        for (auto &device : devices_) {
            if (device && (![controllers containsObject:device->controller] ||
                           std::find(controller_events_->disconnected.begin(), controller_events_->disconnected.end(),
                                     device->controller) != controller_events_->disconnected.end())) {
                stop_engines(*device);
                device.reset();
            }
        }
        controller_events_->disconnected.clear();
        for (GCController *controller in controllers) {
            if (std::any_of(devices_.begin(), devices_.end(), [controller](const auto &device) {
                    return device && device->controller == controller;
                })) {
                continue;
            }
            const auto slot = std::find(devices_.begin(), devices_.end(), std::nullopt);
            if (slot == devices_.end()) {
                break;
            }
            slot->emplace();
            (*slot)->controller = controller;
            (*slot)->generation = next_generation_++;
            GCMotion *motion = controller.motion;
            if (motion.sensorsRequireManualActivation == YES) {
                motion.sensorsActive = YES;
            }
        }
    }

    bool update_pairing() {
        ambiguous_ = controller_count_ > 1 || hid_devices_.size() > 1;
        int slot = -1;
        std::shared_ptr<IOHidHandle> candidate;
        if (!ambiguous_ && controller_count_ == 1 && hid_devices_.size() == 1) {
            const auto match = std::find_if(devices_.begin(), devices_.end(), [](const auto &device) {
                return device.has_value();
            });
            if (match != devices_.end()) {
                const auto &hid = hid_devices_.front();
                const auto generation = (*match)->generation;
                // A handle must disappear before it can be assigned to a different controller.
                if (hid->paired_generation == 0 || hid->paired_generation == generation) {
                    slot = static_cast<int>(match - devices_.begin());
                    candidate = hid;
                    candidate->paired_generation = generation;
                }
            }
        }
        std::lock_guard lock(writer_->mutex);
        const auto revision = writer_->topology_revision.load();
        const uint64_t generation = slot >= 0 ? devices_[slot]->generation : 0;
        if (writer_->paired != candidate || writer_->paired_revision != revision || paired_generation_ != generation) {
            writer_->pending = {};
            writer_->paired = std::move(candidate);
            writer_->paired_revision = revision;
            paired_slot_ = slot;
            paired_generation_ = generation;
            retry_at_.reset();
            if (slot >= 0) {
                writer_->paired->write_failed = false;
                if (devices_[slot]->route == OutputRoute::RawHid && !writer_->paired->lightbar_init_done.load()) {
                    writer_->pending.pending_lightbar_init = true;
                    writer_->changed.notify_one();
                }
                return true;
            }
        }
        if (slot < 0) {
            return false;
        }
        const auto now = Clock::now();
        if (writer_->paired->write_failed.exchange(false)) {
            retry_at_ = now + 250ms;
        }
        if (retry_at_ && now >= *retry_at_) {
            retry_at_.reset();
            return true;
        }
        return false;
    }

    void queue_write(int slot, const OutputState &state, uint32_t dirty, bool initialize_lightbar) {
        if (slot != paired_slot_) {
            return;
        }
        std::lock_guard lock(writer_->mutex);
        if (writer_->paired_revision != writer_->topology_revision.load()) {
            return;
        }
        writer_->current_route = devices_[slot]->route;
        writer_->pending.merge_dirty(dirty, state);
        writer_->pending.pending_lightbar_init |= initialize_lightbar && !writer_->paired->lightbar_init_done.load();
        writer_->changed.notify_one();
    }

    const bool module_pinned_;
    std::shared_ptr<MacWriterState> writer_;
    std::thread thread_;
    std::shared_ptr<ControllerEvents> controller_events_;
    id connect_observer_ = nil;
    id disconnect_observer_ = nil;
    std::array<std::optional<MacDevice>, kMaxDevices> devices_;
    uint64_t next_generation_ = 1;
    std::size_t controller_count_ = 0;
    std::mutex hid_events_mutex_;
    std::vector<HidEvent> hid_events_;
    std::vector<std::shared_ptr<IOHidHandle>> hid_devices_;
    bool hid_scheduled_ = false;
    bool ambiguous_ = false;
    int paired_slot_ = -1;
    uint64_t paired_generation_ = 0;
    std::optional<Clock::time_point> retry_at_;
    std::string hid_error_;
};

} // namespace

std::unique_ptr<DualSenseBackend> create_platform_backend(bool module_pinned) {
    return std::make_unique<MacOSBackend>(module_pinned);
}

} // namespace godot_dualsense::platform
