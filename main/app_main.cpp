// RedBridge: exposes IR-controlled appliances to Apple HomeKit.
//
// Boot order: NVS → storage → IR hardware → device registry → web UI → Wi-Fi → HomeKit.
// The web UI starts before Wi-Fi so it is ready the moment an IP is assigned, and
// HomeKit starts last because it needs the device list and a network.

#include <atomic>
#include <format>
#include <memory>

#include "device_registry.hpp"
#include "device_store.hpp"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "homekit_bridge.hpp"
#include "ir/ir_learner.hpp"
#include "ir/ir_receiver.hpp"
#include "ir/ir_transmitter.hpp"
#include "ir_executor.hpp"
#include "mdns.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "setup_info.hpp"
#include "web_api.hpp"
#include "wifi.hpp"

namespace {

constexpr const char* kTag = "redbridge";
constexpr std::uint32_t kWifiWaitMs = 20'000;

/// Logs and halts. Used for failures the bridge cannot run without; the task watchdog
/// is off for HAP, so park the task instead of spinning.
[[noreturn]] void halt(const char* what, const rb::Error& error)
{
    ESP_LOGE(kTag, "%s: %s", what, error.message.c_str());
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

template <class T>
T must(rb::Result<T> result, const char* what)
{
    if (!result) {
        halt(what, result.error());
    }
    return std::move(*result);
}

void initNvs()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "NVS layout changed, erasing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

std::string serialNumber()
{
    std::uint8_t mac[6]{};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    return std::format("RB-{:02X}{:02X}{:02X}", mac[3], mac[4], mac[5]);
}

/// Publishes http://<hostname>.local/ for the setup UI. Must run after HomeKit starts:
/// esp-homekit-sdk initialises mDNS inside hap_start() and sets the hostname to "MyHost".
void startMdns()
{
    // Already initialised by HAP when HomeKit is up; initialise it here when HomeKit failed.
    if (const esp_err_t err = mdns_init(); err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(kTag, "mDNS unavailable (%s), use the IP address instead", esp_err_to_name(err));
        return;
    }
    mdns_hostname_set(CONFIG_RB_HOSTNAME);
    mdns_instance_name_set(CONFIG_RB_BRIDGE_NAME);
    mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
}

} // namespace

extern "C" void app_main()
{
    ESP_LOGI(kTag, "RedBridge %s starting", esp_app_get_description()->version);
    initNvs();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    // The TCP/IP stack must exist before any socket is opened. The web server starts before
    // Wi-Fi connects, so this cannot live in wifi::connect().
    ESP_ERROR_CHECK(esp_netif_init());

    auto store = must(rb::DeviceStore::mount(), "storage");

    auto transmitter = must(rb::ir::IrTransmitter::create({.gpio = static_cast<gpio_num_t>(CONFIG_RB_IR_TX_GPIO)}),
                            "IR emitter");
    static auto receiver = must(rb::ir::IrReceiver::create({.gpio = static_cast<gpio_num_t>(CONFIG_RB_IR_RX_GPIO)}),
                                "IR receiver");
    static rb::ir::IrLearner learner(*receiver);
    static auto executor = must(rb::IrExecutor::start(std::move(transmitter)), "IR executor");

    static rb::DeviceRegistry registry(std::move(store), *executor, [] { return esp_random(); });
    registry.load();
    // HomeKit starts last, but the listener has to be in place before the web server can
    // change devices from another task. Forward through an atomic pointer set once it is up.
    static std::atomic<rb::HomeKitBridge*> homekitBridge{nullptr};
    registry.addListener([](rb::DeviceRegistry::Change change, const rb::Device& d) {
        if (rb::HomeKitBridge* bridge = homekitBridge.load()) {
            bridge->onRegistryChange(change, d);
        }
    });

    static auto web = must(rb::WebApi::start(registry, learner, {CONFIG_RB_IR_RX_GPIO, CONFIG_RB_IR_TX_GPIO}),
                           "web server");

    if (auto r = rb::wifi::connect(kWifiWaitMs); !r) {
        ESP_LOGW(kTag, "%s", r.error().message.c_str());
    }

    const auto setup = must(rb::loadOrCreateSetupInfo(), "HomeKit setup code");
    const rb::HomeKitBridge::Config hkConfig{
        .name = CONFIG_RB_BRIDGE_NAME,
        .serialNumber = serialNumber(),
        .firmwareVersion = esp_app_get_description()->version,
        .setupCode = setup.code,
        .setupId = setup.id,
    };
    static auto homekit = rb::HomeKitBridge::start(registry, hkConfig);
    startMdns();
    if (!homekit) {
        ESP_LOGE(kTag, "HomeKit unavailable: %s", homekit.error().message.c_str());
        return; // the web UI keeps working for setup and testing
    }
    homekitBridge.store(homekit->get());
    web->setHomeKit(homekit->get());
    ESP_LOGI(kTag, "HomeKit setup code %s, ready on http://%s.local/", setup.code.c_str(), CONFIG_RB_HOSTNAME);
}
