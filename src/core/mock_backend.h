#pragma once

#include "backend.h"
#include "hid_protocol.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace godot_dualsense::core {

enum class MockMode { HidApi, MacOS };

struct MockOutput {
    int backend_slot;
    OutputState state;
    uint32_t dirty;
    OutputRoute route;
    bool immediate;
};

struct MockWrite {
    int backend_slot;
    OutputState state;
    uint32_t dirty;
    CommonReport report;
    bool lightbar_init;
    bool success;
    bool final_drain;
};

struct MockHaptic {
    int backend_slot;
    HapticLocality locality;
    double intensity;
    double sharpness;
    double duration;
};

struct MockObservation {
    int initializations = 0;
    int route_changes = 0;
    int haptic_stops = 0;
    int joined = 0;
    int detached = 0;
    int join_fallbacks = 0;
    int handle_releases = 0;
    int manager_releases = 0;
    int hid_exits = 0;
    std::vector<int> shutdown_steps;
    std::vector<MockOutput> applied;
    std::vector<MockWrite> writes;
    std::vector<MockHaptic> native_haptics;
};

class MockProbe {
public:
    MockObservation snapshot() const;
    void release_blocked_writes();
    bool wait_for_cleanup(int handles, int managers);
    bool wait_for_join_fallback();
    bool wait_for_stop_request();

private:
    friend class MockBackend;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    MockObservation observation_;
    bool release_all_ = false;
};

class MockBackend final : public DualSenseBackend {
public:
    explicit MockBackend(MockMode mode = MockMode::HidApi, bool module_pinned = false);
    ~MockBackend() override;

    void initialize() override;
    void shutdown() override;
    void poll_backend(int64_t now_ms, std::vector<BackendDeviceSnapshot> &devices_out) override;
    void apply_output(int backend_slot, const OutputState &state, uint32_t dirty_mask,
                      OutputRoute route, bool immediate) override;
    bool uses_hid_rumble(int backend_slot, OutputRoute route) const override;
    bool play_native_haptic(int backend_slot, HapticLocality locality, double intensity,
                            double sharpness, double duration) override;
    void stop_haptics(int backend_slot) override;
    void on_route_changing(int backend_slot, OutputRoute old_route, OutputRoute new_route) override;
    void set_background_input(bool enabled) override;
    DeviceDiagnostics get_device_diagnostics(int backend_slot) const override;
    BackendDiagnostics get_backend_diagnostics() const override;

    std::shared_ptr<MockProbe> probe() const;
    void connect(int backend_slot, uint16_t product_id = kProductIdDualSense);
    void remove(int backend_slot);
    void set_raw_devices(std::vector<int> discovery_order);
    void set_input(int backend_slot, const InputState &input);
    void block_writes(int backend_slot);
    void release_writes(int backend_slot);
    void fail_next_write(int backend_slot);
    void block_reads(int backend_slot);
    void fail_read(int backend_slot);
    bool wait_for_blocked_write(int backend_slot);
    bool wait_for_blocked_read(int backend_slot);
    bool wait_idle(int backend_slot);

private:
    struct ManagerHolder;
    struct Worker;
    struct ThreadEntry {
        std::shared_ptr<Worker> worker;
        std::thread thread;
    };

    Worker *find_worker(int backend_slot) const;
    bool raw_available() const;
    void start_worker(ThreadEntry &entry);
    static void run_worker(std::shared_ptr<Worker> worker);

    MockMode mode_;
    bool module_pinned_;
    bool initialized_ = false;
    uint64_t next_generation_ = 1;
    std::vector<int> raw_devices_;
    std::shared_ptr<MockProbe> probe_;
    std::shared_ptr<ManagerHolder> holder_;
    std::vector<ThreadEntry> workers_;
};

} // namespace godot_dualsense::core
