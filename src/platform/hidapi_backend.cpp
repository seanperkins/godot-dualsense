#include "platform_backend.h"

#include "core/hid_protocol.h"

#include <hidapi.h>

#include <cerrno>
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

struct HidDeviceWorker {
    const std::string path;
    const Transport transport;
    std::unique_ptr<hid_device, decltype(&hid_close)> handle;
    mutable std::mutex mutex;
    std::condition_variable changed;
    PendingWriteSlot pending;
    InputState input;
    uint64_t raw_sends = 0;
    bool stop_requested = false;
    bool disconnected = false;
    bool exited = false;
    bool lightbar_init_done = false;

    HidDeviceWorker(std::string path, Transport transport)
        : path(std::move(path)), transport(transport), handle(nullptr, hid_close) {
        pending.pending_lightbar_init = true;
    }

    void run() {
        std::array<uint8_t, 128> input_buffer{};
        if (transport == Transport::Bluetooth) {
            std::array<unsigned char, 64> feature_report{0x05};
            hid_get_feature_report(handle.get(), feature_report.data(), feature_report.size());
        }

        uint8_t sequence = 0;
        bool ok = true;
        while (ok) {
            PendingWriteSlot output;
            bool stopping;
            {
                std::lock_guard lock(mutex);
                output = std::exchange(pending, {});
                stopping = stop_requested;
            }

            if (output.pending_lightbar_init && !lightbar_init_done) {
                ok = send(build_lightbar_init_common(), sequence);
                lightbar_init_done = ok;
                if (ok) {
                    std::lock_guard lock(mutex);
                    output.pending_dirty &= ~pending.pending_dirty;
                    if (!stopping && stop_requested) {
                        output.pending_dirty = 0;
                    }
                }
            }
            if (ok && output.pending_dirty != 0) {
                ok = send(build_common_output(output.pending_state, output.pending_dirty), sequence);
            }
            if (stopping || !ok) {
                break;
            }

            InputState newest;
            bool have_input = false;
            for (int report = 0; report < 64; ++report) {
                {
                    std::lock_guard lock(mutex);
                    if (stop_requested || pending.pending_dirty != 0) {
                        break;
                    }
                }
                const int size = hid_read_timeout(handle.get(), input_buffer.data(), input_buffer.size(),
                                                  report == 0 ? 4 : 0);
                if (size <= 0) {
                    ok = size == 0;
                    break;
                }
                const auto length = static_cast<std::size_t>(size);
                have_input |= transport == Transport::Bluetooth
                    ? decode_bt_input(input_buffer.data(), length, newest)
                    : decode_usb_input(input_buffer.data(), length, newest);
            }
            if (have_input) {
                std::lock_guard lock(mutex);
                input = newest;
            }
        }

        if (!ok) {
            std::lock_guard lock(mutex);
            disconnected = true;
        }
        handle.reset();
        {
            std::lock_guard lock(mutex);
            exited = true;
        }
        changed.notify_all();
    }

private:
    bool send(const CommonReport &common, uint8_t &sequence) {
        int written;
        std::size_t expected;
        if (transport == Transport::Bluetooth) {
            const auto report = build_bt_output(common, sequence);
            sequence = (sequence + 1) & 0x0F;
            written = hid_write(handle.get(), report.data(), report.size());
            expected = report.size();
        } else {
            const auto report = build_usb_output(common);
            written = hid_write(handle.get(), report.data(), report.size());
            expected = report.size();
        }
        if (written != static_cast<int>(expected)) {
            return false;
        }
        std::lock_guard lock(mutex);
        ++raw_sends;
        return true;
    }
};

struct DeviceThread {
    std::shared_ptr<HidDeviceWorker> worker;
    std::thread thread;
    uint64_t generation;
    uint16_t product_id;
};

bool is_dualsense_gamepad(const hid_device_info &info) {
    if (info.product_id != kProductIdDualSense && info.product_id != kProductIdDualSenseEdge) {
        return false;
    }
#ifdef __linux__
    if (info.usage_page == 0 && info.interface_number == 3) {
        return true;
    }
#endif
    return info.usage_page == 0x0001 && info.usage == 0x0005;
}

Transport get_transport(hid_bus_type bus) {
    switch (bus) {
        case HID_API_BUS_USB:
            return Transport::Usb;
        case HID_API_BUS_BLUETOOTH:
            return Transport::Bluetooth;
        default:
            return Transport::Unknown;
    }
}

class HidApiBackend final : public DualSenseBackend {
public:
    explicit HidApiBackend(bool module_pinned) : module_pinned_(module_pinned) {
        retired_.reserve(kMaxDevices);
    }
    ~HidApiBackend() override { shutdown(); }

    void initialize() override {
        if (!initialized_) {
            initialized_ = hid_init() == 0;
        }
    }

    void shutdown() override {
        if (!initialized_) {
            return;
        }
        for (int slot = 0; slot < kMaxDevices; ++slot) {
            retire(slot);
        }
        const auto deadline = Clock::now() + 250ms;
        bool detached = false;
        for (auto &device : retired_) {
            auto &worker = *device.worker;
            std::unique_lock lock(worker.mutex);
            const bool exited = worker.changed.wait_until(lock, deadline, [&worker] { return worker.exited; });
            lock.unlock();
            if (!exited && module_pinned_) {
                device.thread.detach();
                detached = true;
            } else {
                device.thread.join();
            }
        }
        retired_.clear();
        if (!detached) {
            hid_exit();
        }
        initialized_ = false;
    }

    void poll_backend(int64_t now_ms, std::vector<BackendDeviceSnapshot> &devices_out) override {
        devices_out.clear();
        if (!initialized_) {
            return;
        }
        reap_retired();
        for (int slot = 0; slot < kMaxDevices; ++slot) {
            if (auto &device = devices_[slot]) {
                auto &worker = *device->worker;
                std::unique_lock lock(worker.mutex);
                if (worker.disconnected) {
                    lock.unlock();
                    retire(slot);
                }
            }
        }
        if (!last_scan_ || now_ms - *last_scan_ >= 250) {
            last_scan_ = now_ms;
            scan();
        }
        for (int slot = 0; slot < kMaxDevices; ++slot) {
            if (const auto &device = devices_[slot]) {
                const auto &worker = *device->worker;
                std::lock_guard lock(worker.mutex);
                if (!worker.disconnected) {
                    devices_out.push_back({slot, device->generation, device->product_id, -1, worker.transport,
                                           worker.input, false});
                }
            }
        }
    }

    void apply_output(int slot, const OutputState &state, uint32_t dirty, OutputRoute, bool) override {
        if (auto &device = devices_[slot]) {
            auto &worker = *device->worker;
            std::lock_guard lock(worker.mutex);
            if (!worker.disconnected) {
                worker.pending.merge_dirty(dirty, state);
            }
        }
    }

    bool uses_hid_rumble(int, OutputRoute) const override { return true; }
    bool play_native_haptic(int, HapticLocality, double, double, double) override { return false; }
    void on_route_changing(int, OutputRoute, OutputRoute) override {}
    void set_background_input(bool) override {}

    DeviceDiagnostics get_device_diagnostics(int slot) const override {
        DeviceDiagnostics result;
        result.backend = "hidapi";
        if (const auto &device = devices_[slot]) {
            const auto &worker = *device->worker;
            std::lock_guard lock(worker.mutex);
            result.transport = worker.transport;
            result.pairing_status = "direct";
            result.hid_status = worker.disconnected ? "disconnected" : "ready";
            result.raw_sends = worker.raw_sends;
        }
        return result;
    }

    BackendDiagnostics get_backend_diagnostics() const override {
        return {"hidapi", initialized_, 0, permission_warning_, initialized_ ? "" : "hid_init failed"};
    }

private:
    void scan() {
        permission_warning_.clear();
        const std::unique_ptr<hid_device_info, decltype(&hid_free_enumeration)> entries(
            hid_enumerate(kVendorId, 0), hid_free_enumeration);
        std::vector<const hid_device_info *> gamepads;
        for (auto *info = entries.get(); info; info = info->next) {
            if (info->path && is_dualsense_gamepad(*info)) {
                gamepads.push_back(info);
            }
        }

        for (int slot = 0; slot < kMaxDevices; ++slot) {
            const auto &device = devices_[slot];
            if (device && std::none_of(gamepads.begin(), gamepads.end(), [&](const auto *info) {
                    return device->worker->path == info->path;
                })) {
                retire(slot);
            }
        }
        const auto active = std::count_if(devices_.begin(), devices_.end(), [](const auto &device) {
            return device.has_value();
        });
        auto available = kMaxDevices - static_cast<int>(retired_.size()) - active;
        for (const auto *info : gamepads) {
            if (available == 0) {
                break;
            }
            if (!owns_path(info->path)) {
                const auto slot = std::find(devices_.begin(), devices_.end(), std::nullopt);
                open_device(*info, *slot);
                available -= slot->has_value();
            }
        }
    }

    bool owns_path(const char *path) const {
        return std::any_of(devices_.begin(), devices_.end(), [path](const auto &device) {
                   return device && device->worker->path == path;
               }) ||
               std::any_of(retired_.begin(), retired_.end(), [path](const auto &device) {
                   return device.worker->path == path;
               });
    }

    void open_device(const hid_device_info &info, std::optional<DeviceThread> &slot) {
        auto worker = std::make_shared<HidDeviceWorker>(info.path, get_transport(info.bus_type));
        errno = 0;
        hid_device *handle = hid_open_path(info.path);
        if (!handle) {
#ifdef __linux__
            if (errno == EACCES) {
                permission_warning_ = "hidraw permission denied; install 70-dualsense.rules (TAG+=\"uaccess\")";
            }
#endif
            return;
        }
        worker->handle.reset(handle);
        try {
            slot.emplace(DeviceThread{worker, std::thread([worker] { worker->run(); }),
                                      next_generation_++, info.product_id});
        } catch (const std::system_error &) {
            // If thread creation fails, ownership never left the main thread.
        }
    }

    void retire(int slot) {
        auto &device = devices_[slot];
        if (!device) {
            return;
        }
        auto &worker = *device->worker;
        {
            std::lock_guard lock(worker.mutex);
            if (!worker.disconnected) {
                worker.pending.merge_dirty(DIRTY_ALL, {});
            }
            worker.stop_requested = true;
        }
        retired_.push_back(std::move(*device));
        device.reset();
    }

    void reap_retired() {
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [](auto &device) {
            std::unique_lock lock(device.worker->mutex);
            if (!device.worker->exited) {
                return false;
            }
            lock.unlock();
            device.thread.join();
            return true;
        }), retired_.end());
    }

    const bool module_pinned_;
    bool initialized_ = false;
    uint64_t next_generation_ = 1;
    std::optional<int64_t> last_scan_;
    std::string permission_warning_;
    std::array<std::optional<DeviceThread>, kMaxDevices> devices_;
    std::vector<DeviceThread> retired_;
};

} // namespace

std::unique_ptr<DualSenseBackend> create_platform_backend(bool module_pinned) {
    return std::make_unique<HidApiBackend>(module_pinned);
}

} // namespace godot_dualsense::platform
