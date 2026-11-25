#pragma once

#include <string>
#include <vector>

#include "redbridge/device.hpp"

namespace rb {

/// Persists devices as one JSON file each on the LittleFS "storage" partition.
/// Writes go to a temp file first and are renamed into place, so a power cut never
/// leaves a half-written device behind.
class DeviceStore {
public:
    /// Mounts the partition (formatting it on first boot) and creates the device folder.
    [[nodiscard]] static Result<DeviceStore> mount();

    /// Loads every device. Files that fail to parse are logged and skipped, not fatal.
    [[nodiscard]] std::vector<Device> loadAll() const;
    [[nodiscard]] Result<void> save(const Device& device) const;
    [[nodiscard]] Result<void> remove(const DeviceId& id) const;

private:
    DeviceStore() = default;
    [[nodiscard]] static std::string pathFor(const DeviceId& id);
};

} // namespace rb
