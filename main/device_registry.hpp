#pragma once

#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "device_store.hpp"
#include "esp_timer.h"
#include "ir_executor.hpp"
#include "redbridge/device.hpp"
#include "redbridge/planner.hpp"

namespace rb {

/// The single owner of all devices. Every change (from HomeKit, the web API, or a state
/// correction) goes through here, gets validated, persisted, and announced to listeners.
/// Thread-safe.
class DeviceRegistry {
public:
    enum class Change : std::uint8_t {
        Added,
        Updated,      ///< Name, room, commands or bindings changed.
        Removed,
        StateChanged, ///< Assumed state changed. Not raised for HomeKit's own writes.
    };
    enum class Origin : std::uint8_t { HomeKit, Api };

    /// Called after the change is committed, without the registry lock held.
    using Listener = std::function<void(Change, const Device&)>;
    using Edit = std::function<Result<void>(Device&)>;

    DeviceRegistry(DeviceStore store, IrExecutor& executor, RandomSource random);
    ~DeviceRegistry();

    DeviceRegistry(const DeviceRegistry&) = delete;
    DeviceRegistry& operator=(const DeviceRegistry&) = delete;

    void load();
    /// Listeners must be added before the registry is shared with other tasks.
    void addListener(Listener listener);

    [[nodiscard]] std::vector<Device> list() const;
    [[nodiscard]] std::optional<Device> get(const DeviceId& id) const;

    [[nodiscard]] Result<Device> create(std::string name, std::string room, AccessoryType type);
    /// Applies `edit` to a copy, validates it, then commits and saves. The id and type cannot change.
    [[nodiscard]] Result<Device> update(const DeviceId& id, const Edit& edit);
    [[nodiscard]] Result<void> remove(const DeviceId& id);

    /// Plans and queues a HomeKit-style request, then commits the new assumed state.
    [[nodiscard]] Result<Plan> perform(const DeviceId& id, const Request& request, Origin origin);
    /// Sends a sequence without touching the assumed state (the UI's Test button).
    [[nodiscard]] Result<void> test(const DeviceId& id, const Sequence& sequence);
    /// Overrides the assumed state without sending anything, after the physical remote was used.
    [[nodiscard]] Result<Device> correctState(const DeviceId& id, AssumedState state);

private:
    Device* find(const DeviceId& id);
    void notify(Change change, const Device& device) const;
    void markStateDirty(const DeviceId& id);
    void flushState();
    static void onFlushTimer(void* arg);

    mutable std::mutex mutex_;
    std::vector<Device> devices_;
    DeviceStore store_;
    IrExecutor& executor_;
    RandomSource random_;
    std::vector<Listener> listeners_;

    // Assumed state changes on every HomeKit tap; batch those writes to spare the flash.
    std::set<DeviceId> dirty_;
    esp_timer_handle_t flushTimer_ = nullptr;
};

} // namespace rb
