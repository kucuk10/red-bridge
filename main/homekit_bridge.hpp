#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "device_registry.hpp"
#include "hap.h"

namespace rb {

/// Publishes every device as a bridged HomeKit accessory and turns Home app writes into
/// registry requests. Only characteristics that have an IR binding are exposed, so Home
/// never shows a control that would do nothing.
class HomeKitBridge {
public:
    struct Config {
        std::string name;
        std::string serialNumber;
        std::string firmwareVersion;
        std::string setupCode; ///< "XXX-XX-XXX"
        std::string setupId;   ///< 4 characters, used in the QR payload
    };

    /// Builds the accessory database and starts the HAP server. Call once, after Wi-Fi is up.
    [[nodiscard]] static Result<std::unique_ptr<HomeKitBridge>> start(DeviceRegistry& registry, const Config& config);
    ~HomeKitBridge();

    HomeKitBridge(const HomeKitBridge&) = delete;
    HomeKitBridge& operator=(const HomeKitBridge&) = delete;

    /// Registry listener: keeps the accessory database in step with device changes.
    void onRegistryChange(DeviceRegistry::Change change, const Device& device);

    [[nodiscard]] int pairedControllers() const;
    [[nodiscard]] const std::string& setupCode() const { return config_.setupCode; }
    /// The "X-HM://..." payload to encode in the pairing QR code.
    [[nodiscard]] std::string setupPayload() const;

private:
    struct Accessory;

    explicit HomeKitBridge(DeviceRegistry& registry, Config config);
    void addLocked(const Device& device);
    void removeLocked(const DeviceId& id);
    void reflectState(Accessory& acc, const Device& device);
    int handleWrite(Accessory& acc, hap_write_data_t& write);

    static int onWrite(hap_write_data_t writes[], int count, void* servicePriv, void* writePriv);
    static int onIdentify(hap_acc_t* accessory);

    DeviceRegistry& registry_;
    Config config_;
    std::mutex mutex_;
    std::map<DeviceId, std::unique_ptr<Accessory>> accessories_;
};

} // namespace rb
