#include "mock_backend.h"

#include <chrono>
#include <utility>

namespace godot_dualsense::core {
namespace {

using namespace std::chrono_literals;
constexpr auto kWaitTimeout = 3s;
constexpr auto kShutdownTimeout = 250ms;

} // namespace

struct MockBackend::ManagerHolder {
    explicit ManagerHolder(std::shared_ptr<MockProbe> probe) : probe(std::move(probe)) {}
    ~ManagerHolder() {
        std::lock_guard<std::mutex> lock(probe->mutex_);
        ++probe->observation_.manager_releases;
        probe->changed_.notify_all();
    }
    std::shared_ptr<MockProbe> probe;
};

struct MockBackend::Worker {
    std::shared_ptr<MockProbe> probe;
    std::shared_ptr<ManagerHolder> holder;
    BackendDeviceSnapshot snapshot;
    PendingWriteSlot pending;
    MockMode mode = MockMode::MacOS;
    OutputRoute route = OutputRoute::Auto;
    bool connected = true;
    bool disconnect_on_write_failure = false;
    bool paired = false;
    bool stop_requested = false;
    bool exited = false;
    bool write_blocked = false;
    bool read_blocked = false;
    bool writing = false;
    bool reading = false;
    bool fail_write = false;
    bool read_failed = false;
    bool lightbar_init_done = false;
    uint64_t pairing_generation = 0;
    uint64_t raw_sends = 0;
    uint64_t haptics_played = 0;
};

MockObservation MockProbe::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return observation_;
}

void MockProbe::release_blocked_writes() {
    std::lock_guard<std::mutex> lock(mutex_);
    release_all_ = true;
    changed_.notify_all();
}

bool MockProbe::wait_for_cleanup(int handles, int managers) {
    std::unique_lock<std::mutex> lock(mutex_);
    return changed_.wait_for(lock, kWaitTimeout, [&] {
        return observation_.handle_releases >= handles && observation_.manager_releases >= managers;
    });
}

bool MockProbe::wait_for_join_fallback() {
    std::unique_lock<std::mutex> lock(mutex_);
    return changed_.wait_for(lock, kWaitTimeout, [&] { return observation_.join_fallbacks != 0; });
}

bool MockProbe::wait_for_stop_request() {
    std::unique_lock<std::mutex> lock(mutex_);
    return changed_.wait_for(lock, kWaitTimeout, [&] { return !observation_.shutdown_steps.empty(); });
}

MockBackend::MockBackend(MockMode mode, bool module_pinned)
    : mode_(mode), module_pinned_(module_pinned), probe_(std::make_shared<MockProbe>()) {}

MockBackend::~MockBackend() {
    shutdown();
}

std::shared_ptr<MockProbe> MockBackend::probe() const {
    return probe_;
}

void MockBackend::initialize() {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (initialized_) {
        return;
    }
    initialized_ = true;
    ++probe_->observation_.initializations;
    if (mode_ == MockMode::MacOS) {
        holder_ = std::make_shared<ManagerHolder>(probe_);
    }
    for (auto &entry : workers_) {
        if (entry.worker->connected) {
            start_worker(entry);
        }
    }
}

void MockBackend::start_worker(ThreadEntry &entry) {
    entry.worker->holder = holder_;
    entry.worker->mode = mode_;
    entry.worker->disconnect_on_write_failure = mode_ == MockMode::HidApi;
    entry.worker->pending.pending_lightbar_init = mode_ == MockMode::HidApi;
    entry.thread = std::thread(run_worker, entry.worker);
}

void MockBackend::run_worker(std::shared_ptr<Worker> worker) {
    auto &probe = *worker->probe;
    std::unique_lock<std::mutex> lock(probe.mutex_);
    const auto has_output = [&] {
        return worker->pending.pending_dirty != 0 || worker->pending.pending_lightbar_init;
    };
    const auto write = [&](const PendingWriteSlot &batch, bool init, bool final_drain) {
        worker->writing = true;
        probe.changed_.notify_all();
        probe.changed_.wait(lock, [&] { return !worker->write_blocked || probe.release_all_; });
        const bool success = !std::exchange(worker->fail_write, false);
        const auto report = init ? build_lightbar_init_common()
                                 : build_common_output(batch.pending_state, batch.pending_dirty);
        probe.observation_.writes.push_back({worker->snapshot.backend_slot, batch.pending_state,
                                             init ? 0u : batch.pending_dirty, report, init, success, final_drain});
        worker->writing = false;
        if (success) {
            ++worker->raw_sends;
        } else if (worker->disconnect_on_write_failure) {
            worker->connected = false;
        } else {
            worker->snapshot.needs_full_sync = true;
        }
        return success;
    };

    for (;;) {
        probe.changed_.wait(lock, [&] {
            return worker->stop_requested || worker->read_blocked || worker->read_failed || has_output();
        });
        if (!worker->stop_requested && worker->read_blocked) {
            worker->reading = true;
            probe.changed_.notify_all();
            probe.changed_.wait(lock, [&] {
                return worker->stop_requested || worker->read_failed || probe.release_all_;
            });
            worker->reading = false;
            worker->read_blocked = false;
        }
        if (worker->read_failed) {
            worker->connected = false;
            break;
        }
        const bool final_drain = worker->stop_requested;
        auto batch = std::exchange(worker->pending, {});
        const auto pairing_generation = worker->pairing_generation;
        bool ready = true;
        if (batch.pending_lightbar_init && !worker->lightbar_init_done) {
            ready = write(batch, true, final_drain) &&
                    worker->connected && pairing_generation == worker->pairing_generation;
            worker->lightbar_init_done = ready;
            if (worker->mode == MockMode::MacOS) {
                batch.prune_for_route(macos_raw_hid_mask(worker->route), false);
            }
            batch.pending_dirty &= ~worker->pending.pending_dirty;
            if (!final_drain && worker->stop_requested) {
                batch.pending_dirty = 0;
            }
        }
        if (ready && batch.pending_dirty) {
            write(batch, false, final_drain);
        }
        probe.changed_.notify_all();
        if (final_drain || !worker->connected) {
            break;
        }
    }

    ++probe.observation_.handle_releases;
    lock.unlock();
    worker->holder.reset();
    lock.lock();
    worker->exited = true;
    probe.changed_.notify_all();
}

MockBackend::Worker *MockBackend::find_worker(int backend_slot) const {
    const auto found = std::find_if(workers_.rbegin(), workers_.rend(), [&](const auto &entry) {
        return entry.worker->connected && entry.worker->snapshot.backend_slot == backend_slot;
    });
    return found == workers_.rend() ? nullptr : found->worker.get();
}

bool MockBackend::raw_available() const {
    return raw_devices_.size() == 1 && std::count_if(workers_.begin(), workers_.end(), [](const auto &entry) {
        return entry.worker->connected;
    }) == 1;
}

void MockBackend::connect(int backend_slot, uint16_t product_id) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (backend_slot < 0 || find_worker(backend_slot)) {
        return;
    }
    auto worker = std::make_shared<Worker>();
    worker->probe = probe_;
    worker->snapshot.backend_slot = backend_slot;
    worker->snapshot.generation = next_generation_++;
    worker->snapshot.product_id = product_id;
    worker->snapshot.transport = Transport::Usb;
    workers_.push_back({std::move(worker), {}});
    if (initialized_) {
        start_worker(workers_.back());
    }
}

void MockBackend::remove(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->connected = false;
        ++worker->pairing_generation;
        worker->pending = {};
        worker->stop_requested = true;
        probe_->changed_.notify_all();
    }
}

void MockBackend::set_raw_devices(std::vector<int> discovery_order) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    raw_devices_ = std::move(discovery_order);
}

void MockBackend::set_input(int backend_slot, const InputState &input) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->snapshot.input = input;
    }
}

void MockBackend::poll_backend(int64_t, std::vector<BackendDeviceSnapshot> &devices_out) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    const bool paired = mode_ == MockMode::MacOS && raw_available();
    auto entry = workers_.begin();
    while (entry != workers_.end()) {
        auto &worker = *entry->worker;
        if (worker.connected) {
            if (paired && !worker.paired) {
                worker.snapshot.needs_full_sync = true;
            }
            if (!paired && worker.paired) {
                ++worker.pairing_generation;
                worker.lightbar_init_done = false;
                worker.pending = {};
            }
            worker.paired = paired;
            devices_out.push_back(worker.snapshot);
            worker.snapshot.needs_full_sync = false;
        } else if (worker.exited || !entry->thread.joinable()) {
            if (entry->thread.joinable()) {
                entry->thread.join();
            }
            entry = workers_.erase(entry);
            continue;
        }
        ++entry;
    }
}

void MockBackend::apply_output(int backend_slot, const OutputState &state, uint32_t dirty_mask,
                               OutputRoute route, bool immediate) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    auto *worker = find_worker(backend_slot);
    if (!worker) {
        return;
    }
    probe_->observation_.applied.push_back({backend_slot, state, dirty_mask, route, immediate});
    if (mode_ == MockMode::MacOS) {
        if (!worker->paired) {
            return;
        }
        if (route == OutputRoute::Auto) {
            dirty_mask &= DIRTY_PLAYER_LEDS | DIRTY_MIC_LED;
        } else if (route == OutputRoute::Both) {
            dirty_mask &= ~DIRTY_RUMBLE;
        } else if ((dirty_mask & DIRTY_LIGHTBAR) && !worker->lightbar_init_done) {
            worker->pending.pending_lightbar_init = true;
        }
    }
    if (mode_ == MockMode::HidApi && (dirty_mask & DIRTY_LIGHTBAR) && !worker->lightbar_init_done) {
        worker->pending.pending_lightbar_init = true;
    }
    worker->pending.merge_dirty(dirty_mask, state);
    probe_->changed_.notify_all();
}

bool MockBackend::uses_hid_rumble(int backend_slot, OutputRoute route) const {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    const auto *worker = find_worker(backend_slot);
    return worker && (mode_ == MockMode::HidApi || (worker->paired && route == OutputRoute::RawHid));
}

bool MockBackend::play_native_haptic(int backend_slot, HapticLocality locality, double intensity,
                                     double sharpness, double duration) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    auto *worker = find_worker(backend_slot);
    if (!worker || mode_ != MockMode::MacOS || worker->route == OutputRoute::RawHid) {
        return false;
    }
    ++worker->haptics_played;
    probe_->observation_.native_haptics.push_back({backend_slot, locality, intensity, sharpness, duration});
    return true;
}

void MockBackend::stop_haptics(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (mode_ == MockMode::MacOS && find_worker(backend_slot)) {
        ++probe_->observation_.haptic_stops;
    }
}

void MockBackend::on_route_changing(int backend_slot, OutputRoute old_route, OutputRoute new_route) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        ++probe_->observation_.route_changes;
        worker->route = new_route;
        if (mode_ == MockMode::MacOS && worker->paired) {
            worker->pending.prune_for_route(macos_raw_hid_mask(new_route), new_route == OutputRoute::RawHid);
            if (old_route == OutputRoute::RawHid && new_route != OutputRoute::RawHid) {
                worker->pending.merge_dirty(DIRTY_RUMBLE, OutputState{});
            }
            if (worker->pending.pending_dirty != 0 || worker->pending.pending_lightbar_init) {
                probe_->changed_.notify_all();
            }
        }
    }
}

void MockBackend::set_background_input(bool) {}

DeviceDiagnostics MockBackend::get_device_diagnostics(int backend_slot) const {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    DeviceDiagnostics diagnostics;
    if (const auto *worker = find_worker(backend_slot)) {
        diagnostics.backend = "mock";
        diagnostics.transport = worker->snapshot.transport;
        diagnostics.raw_sends = worker->raw_sends;
        diagnostics.haptics_played = worker->haptics_played;
        diagnostics.route = worker->route;
        if (mode_ == MockMode::MacOS) {
            const auto connected = std::count_if(workers_.begin(), workers_.end(), [](const auto &entry) {
                return entry.worker->connected;
            });
            diagnostics.pairing_status = worker->paired ? "paired" :
                (connected > 1 || raw_devices_.size() > 1 ? "ambiguous" : "unpaired");
        }
        diagnostics.hid_status = mode_ == MockMode::HidApi || worker->paired ? "ready" : "unavailable";
    }
    return diagnostics;
}

BackendDiagnostics MockBackend::get_backend_diagnostics() const {
    return {"mock", initialized_, 0, {}, {}};
}

void MockBackend::block_writes(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->write_blocked = true;
    }
}

void MockBackend::release_writes(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->write_blocked = false;
        probe_->changed_.notify_all();
    }
}

void MockBackend::fail_next_write(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->fail_write = true;
    }
}

void MockBackend::block_reads(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->read_blocked = true;
        probe_->changed_.notify_all();
    }
}

void MockBackend::fail_read(int backend_slot) {
    std::lock_guard<std::mutex> lock(probe_->mutex_);
    if (auto *worker = find_worker(backend_slot)) {
        worker->read_failed = true;
        probe_->changed_.notify_all();
    }
}

bool MockBackend::wait_for_blocked_write(int backend_slot) {
    std::unique_lock<std::mutex> lock(probe_->mutex_);
    const auto *worker = find_worker(backend_slot);
    return worker && probe_->changed_.wait_for(lock, kWaitTimeout, [&] {
        return worker->writing && worker->write_blocked;
    });
}

bool MockBackend::wait_for_blocked_read(int backend_slot) {
    std::unique_lock<std::mutex> lock(probe_->mutex_);
    const auto *worker = find_worker(backend_slot);
    return worker && probe_->changed_.wait_for(lock, kWaitTimeout, [&] { return worker->reading; });
}

bool MockBackend::wait_idle(int backend_slot) {
    std::unique_lock<std::mutex> lock(probe_->mutex_);
    const auto *worker = find_worker(backend_slot);
    return worker && probe_->changed_.wait_for(lock, kWaitTimeout, [&] {
        return !worker->writing && worker->pending.pending_dirty == 0 && !worker->pending.pending_lightbar_init;
    });
}

void MockBackend::shutdown() {
    if (!initialized_) {
        return;
    }
    std::unique_lock<std::mutex> lock(probe_->mutex_);
    auto &observation = probe_->observation_;
    observation.shutdown_steps.push_back(1);
    for (auto &entry : workers_) {
        entry.worker->stop_requested = true;
    }
    probe_->changed_.notify_all();

    const auto deadline = std::chrono::steady_clock::now() + kShutdownTimeout;
    observation.shutdown_steps.push_back(2);
    bool detached_any = false;
    for (auto &entry : workers_) {
        if (!entry.thread.joinable()) {
            continue;
        }
        const bool exited = probe_->changed_.wait_until(lock, deadline, [&] { return entry.worker->exited; });
        if (!exited && module_pinned_) {
            entry.thread.detach();
            detached_any = true;
            ++observation.detached;
            continue;
        }
        if (!exited) {
            ++observation.join_fallbacks;
            probe_->changed_.notify_all();
        }
        lock.unlock();
        entry.thread.join();
        lock.lock();
        ++observation.joined;
    }

    observation.shutdown_steps.push_back(3);
    observation.shutdown_steps.push_back(4);
    observation.shutdown_steps.push_back(5);
    if (mode_ == MockMode::HidApi && !detached_any) {
        ++observation.hid_exits;
    }
    lock.unlock();
    holder_.reset();
    lock.lock();
    workers_.clear();
    initialized_ = false;
    observation.shutdown_steps.push_back(6);
}

} // namespace godot_dualsense::core
