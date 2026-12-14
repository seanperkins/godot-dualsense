#include "core/manager.h"
#include "core/mock_backend.h"

#include <chrono>
#include <limits>
#include <thread>

using namespace godot_dualsense::core;
using namespace std::chrono_literals;

void check(bool, const char *, int);
void run_case(const char *, void (*)());
#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

namespace {
struct Fixture {
    explicit Fixture(MockMode mode = MockMode::HidApi, bool pinned = false)
        : mock(new MockBackend(mode, pinned)), probe(mock->probe()),
          manager(std::unique_ptr<DualSenseBackend>(mock)) {}
    ~Fixture() { probe->release_blocked_writes(); }
    MockBackend *mock;
    std::shared_ptr<MockProbe> probe;
    DualSenseManager manager;
};

void lazy_and_slots() {
    Fixture f;
    f.mock->connect(10);
    f.manager.flush();
    f.manager.reset();
    f.manager.reset_all();
    f.manager.shutdown();
    CHECK(f.probe->snapshot().initializations == 0);
    CHECK(f.manager.get_device_count() == 0);
    CHECK(f.probe->snapshot().initializations == 1);
    f.mock->connect(20, kProductIdDualSenseEdge);
    auto events = f.manager.poll(0);
    CHECK(events.size() == 2 && events[0].connected && events[0].device_id == 0);
    CHECK(events[1].connected && events[1].device_id == 1);
    CHECK(f.manager.get_device_name(1) == "DualSense Edge");
    CHECK(f.manager.get_device_ids() == std::vector<int>{0, 1});

    f.manager.set_lightbar({1, 0, 0}, 1);
    f.manager.flush();
    CHECK(f.mock->wait_idle(20));
    auto report = f.probe->snapshot();
    CHECK(std::count_if(report.writes.begin(), report.writes.end(), [](const auto &write) {
        return !write.lightbar_init;
    }) == 1);
    CHECK(std::any_of(report.writes.begin(), report.writes.end(), [](const auto &write) {
        return write.backend_slot == 20 && write.dirty == DIRTY_LIGHTBAR;
    }));

    f.mock->remove(10);
    f.mock->connect(30);
    events = f.manager.poll(1);
    CHECK(events.size() == 2 && !events[0].connected && events[0].device_id == 0);
    CHECK(events[1].connected && events[1].device_id == 0);
    CHECK(f.manager.get_product_id(0) == kProductIdDualSense);
    CHECK(f.manager.get_product_id(1) == kProductIdDualSenseEdge);

    f.mock->remove(30);
    f.mock->connect(30, kProductIdDualSenseEdge);
    events = f.manager.poll(2);
    CHECK(events.size() == 2 && !events[0].connected && events[1].connected);
    CHECK(events[0].device_id == events[1].device_id);
    CHECK(f.manager.get_product_id(0) == kProductIdDualSenseEdge);
}

void pairing_and_replay() {
    Fixture f(MockMode::MacOS);
    f.mock->connect(10);
    f.mock->connect(20);
    f.mock->set_raw_devices({20, 10});
    f.manager.poll(0);
    CHECK(f.manager.get_diagnostics(0).pairing_status == "ambiguous");
    CHECK(f.manager.get_diagnostics(1).pairing_status == "ambiguous");
    f.manager.set_output_route(1, 0);
    f.manager.set_output_route(1, 1);
    f.manager.set_player_leds(10, 0);
    f.manager.set_lightbar({0.5, 0, 1}, 1);
    f.manager.flush();
    CHECK(f.probe->snapshot().writes.empty());

    f.mock->remove(10);
    f.mock->set_raw_devices({20});
    f.manager.poll(1);
    CHECK(f.mock->wait_idle(20));
    auto writes = f.probe->snapshot().writes;
    CHECK(writes.size() == 2 && writes[0].backend_slot == 20 && writes[0].lightbar_init);
    CHECK(writes[1].dirty == DIRTY_LIGHTBAR && writes[1].state.lightbar == Rgb{0.5, 0, 1});
    f.mock->fail_next_write(20);
    f.manager.set_lightbar({1, 0, 0}, 1);
    f.manager.flush();
    CHECK(f.mock->wait_idle(20));
    CHECK(f.probe->snapshot().writes.back().success == false);
    f.manager.poll(2);
    CHECK(f.mock->wait_idle(20));
    writes = f.probe->snapshot().writes;
    CHECK(writes.size() == 4 && writes.back().success && writes.back().dirty == DIRTY_LIGHTBAR);
    CHECK(writes.back().state.lightbar == Rgb{1, 0, 0});
}

void pending_merge_and_route() {
    PendingWriteSlot pending;
    OutputState light;
    light.lightbar = {1, 0, 0};
    pending.merge_dirty(DIRTY_LIGHTBAR, light);
    OutputState trigger;
    trigger.left_trigger = {TriggerMode::Feedback, 0.25, 0, 0.5};
    pending.merge_dirty(DIRTY_LEFT_TRIGGER, trigger);
    CHECK(pending.pending_dirty == (DIRTY_LIGHTBAR | DIRTY_LEFT_TRIGGER));
    CHECK(pending.pending_state.lightbar == light.lightbar && pending.pending_state.left_trigger == trigger.left_trigger);

    Fixture f(MockMode::MacOS);
    f.mock->connect(10);
    f.mock->set_raw_devices({10});
    f.manager.poll(0);
    f.manager.set_output_route(1);
    f.manager.set_lightbar(light.lightbar);
    f.manager.flush();
    CHECK(f.mock->wait_idle(10));
    const auto start = f.probe->snapshot().writes.size();
    f.mock->block_writes(10);
    f.manager.set_rumble(0.4, 0.7);
    f.manager.flush();
    CHECK(f.mock->wait_for_blocked_write(10));
    f.manager.set_output_route(0);
    f.manager.set_player_leds(10);
    f.manager.flush();
    f.mock->release_writes(10);
    CHECK(f.mock->wait_idle(10));
    const auto result = f.probe->snapshot();
    CHECK(result.route_changes == 2 && result.writes.size() == start + 2);
    const auto &clear = result.writes.back();
    CHECK((clear.dirty & (DIRTY_PLAYER_LEDS | DIRTY_RUMBLE)) == (DIRTY_PLAYER_LEDS | DIRTY_RUMBLE));
    CHECK(clear.state.rumble == RumbleState{} && clear.state.player_leds == 10);
}

void failed_lightbar_init() {
    Fixture f(MockMode::MacOS);
    f.mock->connect(10);
    f.mock->set_raw_devices({10});
    f.manager.poll(0);
    f.manager.set_output_route(1);
    f.mock->fail_next_write(10);
    f.manager.set_lightbar({1, 1, 1});
    f.manager.flush();
    CHECK(f.mock->wait_idle(10));
    auto writes = f.probe->snapshot().writes;
    CHECK(writes.size() == 1 && writes[0].lightbar_init && !writes[0].success);
    f.manager.poll(1);
    CHECK(f.mock->wait_idle(10));
    writes = f.probe->snapshot().writes;
    CHECK(writes.size() == 3 && writes[1].lightbar_init && writes[1].success);
    CHECK(writes[2].dirty == DIRTY_LIGHTBAR && writes[2].success);
}

void rumble_and_timers() {
    Fixture f;
    f.mock->connect(10);
    f.manager.poll(100);
    f.manager.set_rumble(0.3, 0.8);
    f.manager.flush();
    f.manager.play_haptic(2, 0.9, 0.5);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{0.9, 0.8});
    CHECK(f.probe->snapshot().applied.back().immediate);
    f.manager.poll(149);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{0.9, 0.8});
    f.manager.poll(150);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{0.3, 0.8});
    auto applied = f.probe->snapshot().applied.size();
    f.manager.poll(2149);
    CHECK(f.probe->snapshot().applied.size() == applied);
    f.manager.poll(2150);
    CHECK(f.probe->snapshot().applied.size() == ++applied);
    CHECK(f.probe->snapshot().applied.back().dirty == DIRTY_RUMBLE);

    f.manager.set_rumble(1, 1, 1e300);
    f.manager.flush();
    f.manager.poll(12149);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{1, 1});
    f.manager.poll(12150);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{});
    f.manager.play_haptic(3, 1, 0.5, 1e300);
    f.manager.poll(17149);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{0.2, 1});
    f.manager.poll(17150);
    CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{});

    int64_t now = 17150;
    for (double bad : {std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::quiet_NaN()}) {
        f.manager.set_rumble(0, 0.8, bad);
        f.manager.flush();
        f.manager.play_haptic(4, 1, 0, bad);
        CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{1, 0.8});
        now += 50;
        f.manager.poll(now);
        CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{0, 0.8});
        now += 100;
        f.manager.poll(now);
        CHECK(f.probe->snapshot().applied.back().state.rumble == RumbleState{0, 0.8});
        f.manager.reset();
    }
}

void native_haptics_and_validation() {
    Fixture f(MockMode::MacOS);
    f.mock->connect(10);
    f.manager.poll(0);
    f.manager.set_rumble(0.5, 0.4);
    f.manager.flush();
    f.manager.play_haptic(0, 2.0, -1, 1e300);
    auto observation = f.probe->snapshot();
    CHECK(observation.native_haptics.size() == 1);
    CHECK(observation.native_haptics[0].intensity == 1 && observation.native_haptics[0].sharpness == 0);
    CHECK(observation.native_haptics[0].duration == 5);
    const auto count = observation.applied.size();
    f.manager.poll(5000);
    for (auto too_high : {2, 3, 5, 6, 16, 32}) {
        CHECK(!f.manager.is_device_connected(too_high));
    }
    const auto huge = std::numeric_limits<int64_t>::max();
    for (const auto bad : {int64_t{-1}, int64_t{2}, huge}) {
        f.manager.set_trigger_off(bad);
        f.manager.set_trigger_feedback(bad, 0, 1);
        f.manager.set_trigger_weapon(bad, 0, 1, 1);
        f.manager.set_trigger_vibration(bad, 0, 1, 1);
        f.manager.set_trigger_slope(bad, 0, 1, 0, 1);
        CHECK(!f.manager.is_touch_active(bad));
        CHECK(f.manager.get_touch_position(bad).x == 0);
    }
    for (const auto bad : {int64_t{-1}, huge}) {
        f.manager.set_mic_led(bad);
        f.manager.set_output_route(bad);
        f.manager.set_player_leds(bad);
        f.manager.set_player_led_count(bad);
        f.manager.play_haptic(bad, 1, 1);
        f.manager.reset(bad);
        CHECK(f.manager.get_product_id(bad) == 0 && f.manager.get_battery_level(bad) == -1);
    }
    f.manager.set_mic_led(3);
    f.manager.set_output_route(3);
    f.manager.set_player_leds(32);
    f.manager.set_player_led_count(6);
    f.manager.play_haptic(5, 1, 1);
    f.manager.set_rumble(1, 1, 0, 16);
    f.manager.set_lightbar({1, 0, 0}, huge);
    f.manager.flush();
    observation = f.probe->snapshot();
    CHECK(observation.applied.size() == count && observation.native_haptics.size() == 1);
    f.manager.reset();
    CHECK(f.probe->snapshot().haptic_stops == 1);
}

void clean_shutdown() {
    Fixture f(MockMode::MacOS);
    f.mock->connect(10);
    f.mock->set_raw_devices({10});
    f.manager.poll(0);
    f.manager.set_output_route(1);
    f.manager.set_trigger_feedback(0, 0, 1);
    f.manager.set_rumble(0.6, 0.8);
    f.manager.flush();
    CHECK(f.mock->wait_idle(10));
    f.mock->block_writes(10);
    f.manager.set_rumble(0.9, 0.9);
    f.manager.flush();
    CHECK(f.mock->wait_for_blocked_write(10));
    std::thread release([probe = f.probe] {
        probe->wait_for_stop_request();
        probe->release_blocked_writes();
    });
    f.manager.shutdown();
    release.join();
    const auto observation = f.probe->snapshot();
    CHECK(observation.shutdown_steps == std::vector<int>{1, 2, 3, 4, 5, 6});
    CHECK(observation.joined == 1 && observation.detached == 0);
    CHECK(observation.handle_releases == 1 && observation.manager_releases == 1);
    CHECK(observation.applied.back().dirty == DIRTY_ALL && observation.applied.back().immediate);
    CHECK(observation.writes.back().dirty == DIRTY_ALL && observation.writes.back().final_drain);
    CHECK(observation.writes.back().state.rumble == RumbleState{});
    CHECK(observation.writes.back().state.left_trigger.mode == TriggerMode::Off);
    f.manager.shutdown();
    CHECK(f.probe->snapshot().shutdown_steps.size() == 6);
}

void input_queries() {
    Fixture f;
    f.mock->connect(10);
    InputState input;
    input.touch[0] = {false, {1, 1}};
    input.touch[1] = {true, {-0.5, 0.75}};
    input.touchpad_pressed = true;
    input.mute_pressed = true;
    input.accelerometer = {0, -1, 0};
    input.gyroscope = {1, 2, 3};
    input.battery_level = 0.7;
    input.battery_state = BatteryState::Charging;
    f.mock->set_input(10, input);
    f.manager.poll(0);
    CHECK(!f.manager.is_touch_active(0) && f.manager.get_touch_position(0).x == 0);
    CHECK(f.manager.is_touch_active(1) && f.manager.get_touch_position(1).y == 0.75);
    CHECK(f.manager.is_touchpad_pressed() && f.manager.is_mute_pressed());
    CHECK(f.manager.get_accelerometer().y == -1 && f.manager.get_gyroscope().z == 3);
    CHECK(f.manager.get_battery_state() == BatteryState::Charging && f.manager.get_battery_level() == 0.7);
    CHECK(f.manager.get_transport() == Transport::Usb && f.manager.get_player_index() == -1);
    f.mock->remove(10);
    f.manager.poll(1);
    CHECK(f.manager.get_transport() == Transport::None && !f.manager.is_mute_pressed());
    CHECK(f.manager.get_battery_state() == BatteryState::Unknown && f.manager.get_battery_level() == -1);
}

void pinned_shutdown() {
    Fixture f(MockMode::MacOS, true);
    f.mock->connect(10);
    f.mock->set_raw_devices({10});
    f.manager.poll(0);
    f.manager.set_output_route(1);
    f.mock->block_writes(10);
    f.manager.set_rumble(1, 1);
    f.manager.flush();
    CHECK(f.mock->wait_for_blocked_write(10));
    f.manager.shutdown();
    auto observation = f.probe->snapshot();
    CHECK(observation.detached == 1 && observation.joined == 0);
    CHECK(observation.handle_releases == 0 && observation.manager_releases == 0);
    f.probe->release_blocked_writes();
    CHECK(f.probe->wait_for_cleanup(1, 1));
    observation = f.probe->snapshot();
    CHECK(observation.handle_releases == 1 && observation.manager_releases == 1);
    CHECK(observation.writes.back().final_drain && observation.writes.back().state.rumble == RumbleState{});
}

void pinned_hid_shutdown() {
    Fixture f(MockMode::HidApi, true);
    for (int slot : {0, 1}) {
        f.mock->connect(slot);
    }
    f.manager.poll(0);
    for (int slot : {0, 1}) {
        CHECK(f.mock->wait_idle(slot));
        f.mock->block_writes(slot);
        f.manager.set_rumble(1, 1, 0, slot);
    }
    f.manager.flush();
    for (int slot : {0, 1}) {
        CHECK(f.mock->wait_for_blocked_write(slot));
    }
    f.manager.shutdown();
    auto observation = f.probe->snapshot();
    CHECK(observation.detached == 2 && observation.handle_releases == 0 && observation.hid_exits == 0);
    f.probe->release_blocked_writes();
    CHECK(f.probe->wait_for_cleanup(2, 0));
    observation = f.probe->snapshot();
    CHECK(observation.handle_releases == 2 && observation.hid_exits == 0);
    CHECK(std::count_if(observation.writes.begin(), observation.writes.end(), [](const auto &write) {
        return write.final_drain && write.dirty == DIRTY_ALL && write.state.rumble == RumbleState{};
    }) == 2);
}

void unpinned_shutdown() {
    Fixture f(MockMode::HidApi, false);
    f.mock->connect(10);
    f.manager.poll(0);
    f.mock->block_writes(10);
    f.manager.set_rumble(1, 1);
    f.manager.flush();
    CHECK(f.mock->wait_for_blocked_write(10));
    std::thread release([probe = f.probe] {
        if (probe->wait_for_join_fallback()) {
            probe->release_blocked_writes();
        }
    });
    f.manager.shutdown();
    release.join();
    const auto observation = f.probe->snapshot();
    CHECK(observation.detached == 0 && observation.joined == 1 && observation.join_fallbacks == 1);
    CHECK(observation.handle_releases == 1 && observation.hid_exits == 1);
    CHECK(observation.writes.back().final_drain);
}

void removal_and_read_failure() {
    Fixture mac(MockMode::MacOS);
    mac.mock->connect(10);
    mac.mock->set_raw_devices({10});
    mac.manager.poll(0);
    mac.manager.set_output_route(1);
    mac.mock->block_writes(10);
    mac.manager.set_rumble(1, 1);
    mac.manager.flush();
    CHECK(mac.mock->wait_for_blocked_write(10));
    mac.mock->remove(10);
    auto events = mac.manager.poll(1);
    CHECK(events.size() == 1 && !events[0].connected && mac.probe->snapshot().handle_releases == 0);
    mac.probe->release_blocked_writes();
    CHECK(mac.probe->wait_for_cleanup(1, 0));

    Fixture hid;
    hid.mock->connect(20);
    hid.manager.poll(0);
    CHECK(hid.mock->wait_idle(20));
    const auto writes_before = hid.probe->snapshot().writes.size();
    hid.mock->block_reads(20);
    CHECK(hid.mock->wait_for_blocked_read(20));
    hid.manager.set_rumble(1, 1);
    hid.manager.flush();
    CHECK(hid.probe->snapshot().handle_releases == 0 && hid.probe->snapshot().writes.size() == writes_before);
    hid.mock->fail_read(20);
    CHECK(hid.probe->wait_for_cleanup(1, 0));
    events = hid.manager.poll(1);
    CHECK(events.size() == 1 && !events[0].connected);
    CHECK(hid.probe->snapshot().handle_releases == 1 && hid.probe->snapshot().writes.size() == writes_before);
}

void route_prunes_stale_hid_fields() {
    Fixture f(MockMode::MacOS);
    f.mock->connect(10);
    f.mock->set_raw_devices({10});
    f.manager.poll(0);
    CHECK(f.mock->wait_idle(10));

    // Block writer with an in-flight LED write so subsequent RAW_HID fields stay queued.
    f.mock->block_writes(10);
    f.manager.set_player_leds(1);
    f.manager.flush();
    CHECK(f.mock->wait_for_blocked_write(10));

    f.manager.set_output_route(1); // RAW_HID
    f.manager.set_lightbar({1, 0, 0});
    f.manager.set_trigger_feedback(1, 0.2, 0.8);
    f.manager.set_rumble(0.5, 0.5);
    f.manager.flush();

    // Switch back to AUTO and set blue before the writer drains.
    f.manager.set_output_route(0); // AUTO
    f.manager.set_lightbar({0, 0, 1});
    f.manager.set_player_leds(4);
    f.manager.flush();
    const auto before_release = f.probe->snapshot().writes.size();
    f.probe->release_blocked_writes();
    CHECK(f.mock->wait_idle(10));

    const auto writes = f.probe->snapshot().writes;
    CHECK(writes.size() > before_release);
    for (std::size_t i = before_release; i < writes.size(); ++i) {
        CHECK(!writes[i].lightbar_init);
        CHECK((writes[i].dirty & (DIRTY_LEFT_TRIGGER | DIRTY_RIGHT_TRIGGER | DIRTY_LIGHTBAR)) == 0);
    }
    const auto &drained = writes.back();
    CHECK((drained.dirty & DIRTY_RUMBLE) != 0);
    CHECK(drained.report[2] == 0 && drained.report[3] == 0);
    CHECK((drained.dirty & DIRTY_PLAYER_LEDS) != 0 && drained.report[43] == (4 | 0x20));

    Fixture f2(MockMode::MacOS);
    f2.mock->connect(10);
    f2.mock->set_raw_devices({10});
    f2.manager.poll(0);
    CHECK(f2.mock->wait_idle(10));
    f2.mock->block_writes(10);
    f2.manager.set_player_leds(2);
    f2.manager.flush();
    CHECK(f2.mock->wait_for_blocked_write(10));

    f2.manager.set_output_route(2); // BOTH
    f2.manager.set_trigger_feedback(0, 0.1, 0.9);
    f2.manager.set_lightbar({0, 1, 0});
    f2.manager.flush();

    f2.manager.set_output_route(0); // AUTO
    f2.manager.set_player_leds(8);
    f2.manager.flush();
    const auto before_both = f2.probe->snapshot().writes.size();
    f2.probe->release_blocked_writes();
    CHECK(f2.mock->wait_idle(10));
    const auto after_both = f2.probe->snapshot().writes;
    CHECK(after_both.size() > before_both);
    for (std::size_t i = before_both; i < after_both.size(); ++i) {
        CHECK(!after_both[i].lightbar_init);
        CHECK((after_both[i].dirty & (DIRTY_LEFT_TRIGGER | DIRTY_RIGHT_TRIGGER | DIRTY_LIGHTBAR)) == 0);
    }
    CHECK((after_both.back().dirty & DIRTY_PLAYER_LEDS) != 0 && after_both.back().report[43] == (8 | 0x20));

    // Multi-hop RAW -> AUTO -> BOTH and RAW -> BOTH -> AUTO before drain must preserve raw (0, 0) rumble stop.
    for (const auto hops : {std::pair<int, int>{0, 2}, std::pair<int, int>{2, 0}}) {
        Fixture f3(MockMode::MacOS);
        f3.mock->connect(10);
        f3.mock->set_raw_devices({10});
        f3.manager.poll(0);
        CHECK(f3.mock->wait_idle(10));
        f3.manager.set_output_route(1);
        f3.manager.set_rumble(0.7, 0.7);
        f3.manager.flush();
        CHECK(f3.mock->wait_idle(10));

        f3.mock->block_writes(10);
        f3.manager.set_player_leds(1);
        f3.manager.flush();
        CHECK(f3.mock->wait_for_blocked_write(10));

        f3.manager.set_output_route(hops.first);
        f3.manager.set_output_route(hops.second);
        f3.manager.flush();
        const auto before_hop = f3.probe->snapshot().writes.size();
        f3.probe->release_blocked_writes();
        CHECK(f3.mock->wait_idle(10));
        const auto after_hop = f3.probe->snapshot().writes;
        CHECK(after_hop.size() > before_hop);
        const auto &clear_write = after_hop.back();
        CHECK((clear_write.dirty & DIRTY_RUMBLE) != 0);
        CHECK(clear_write.report[2] == 0 && clear_write.report[3] == 0);
    }

    // Same-route reset/shutdown arriving while lightbar_init is in flight suppresses superseded nonzero fields.
    Fixture f4(MockMode::MacOS);
    f4.mock->connect(10);
    f4.mock->set_raw_devices({10});
    f4.manager.poll(0);
    CHECK(f4.mock->wait_idle(10));
    f4.manager.set_output_route(1); // RAW_HID
    f4.mock->block_writes(10);
    f4.manager.set_lightbar({1, 0, 0});
    f4.manager.set_rumble(1, 1);
    f4.manager.flush();
    CHECK(f4.mock->wait_for_blocked_write(10)); // blocked inside lightbar_init
    f4.manager.reset();
    f4.probe->release_blocked_writes();
    CHECK(f4.mock->wait_idle(10));
    const auto post_init = f4.probe->snapshot().writes;
    CHECK(post_init.size() == 2);
    CHECK(post_init[0].lightbar_init);
    CHECK(!post_init[1].lightbar_init);
    CHECK(post_init[1].report[2] == 0 && post_init[1].report[3] == 0);
    CHECK(post_init[1].report[44] == 0 && post_init[1].report[45] == 0 && post_init[1].report[46] == 0);
}
} // namespace

void run_manager_tests() {
    run_case("lazy initialization and deterministic slots", lazy_and_slots);
    run_case("ambiguous pairing and full sync replay", pairing_and_replay);
    run_case("per-field pending merge and outgoing route clear", pending_merge_and_route);
    run_case("failed lightbar initialization is retried before RGB", failed_lightbar_init);
    run_case("layered rumble, keepalive, expiry and duration clamps", rumble_and_timers);
    run_case("native haptics, route gating and integer bounds", native_haptics_and_validation);
    run_case("per-device input queries and disconnected defaults", input_queries);
    run_case("ordered shutdown and final reset drain", clean_shutdown);
    run_case("pinned timeout keeps handles alive across detach", pinned_shutdown);
    run_case("pinned HID shutdown retains global state across two detaches", pinned_hid_shutdown);
    run_case("unpinned timeout joins the blocked worker", unpinned_shutdown);
    run_case("macOS removal and hidapi read failure preserve ownership", removal_and_read_failure);
    run_case("route switch prunes disallowed queued HID fields", route_prunes_stale_hid_fields);
}
