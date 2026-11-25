#include "wifi.hpp"

#include <algorithm>
#include <cstring>
#include <format>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/timers.h"
#include "sdkconfig.h"

namespace rb::wifi {
namespace {

constexpr const char* kTag = "wifi";
constexpr EventBits_t kConnectedBit = BIT0;
constexpr std::uint32_t kMaxBackoffMs = 30'000;

EventGroupHandle_t gEvents = nullptr;
esp_netif_t* gNetif = nullptr;
TimerHandle_t gRetryTimer = nullptr;
std::uint32_t gBackoffMs = 1000;

void retry(TimerHandle_t)
{
    esp_wifi_connect();
}

void onEvent(void*, esp_event_base_t base, std::int32_t id, void* data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(gEvents, kConnectedBit);
        const auto* info = static_cast<wifi_event_sta_disconnected_t*>(data);
        ESP_LOGW(kTag, "disconnected (reason %d), retrying in %u ms", info->reason, static_cast<unsigned>(gBackoffMs));
        xTimerChangePeriod(gRetryTimer, pdMS_TO_TICKS(gBackoffMs), 0);
        xTimerStart(gRetryTimer, 0);
        gBackoffMs = std::min(gBackoffMs * 2, kMaxBackoffMs);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const auto* got = static_cast<ip_event_got_ip_t*>(data);
        ESP_LOGI(kTag, "connected, IP " IPSTR, IP2STR(&got->ip_info.ip));
        gBackoffMs = 1000;
        xEventGroupSetBits(gEvents, kConnectedBit);
    }
}

} // namespace

Result<void> connect(std::uint32_t timeoutMs)
{
    if (std::strlen(CONFIG_RB_WIFI_SSID) == 0) {
        return fail(ErrorCode::InvalidArgument, "Wi-Fi SSID is not set: run `idf.py menuconfig` → RedBridge");
    }

    gEvents = xEventGroupCreate();
    gRetryTimer = xTimerCreate("wifi_retry", pdMS_TO_TICKS(gBackoffMs), pdFALSE, nullptr, &retry);
    gNetif = esp_netif_create_default_wifi_sta(); // esp_netif_init() is done in app_main
    esp_netif_set_hostname(gNetif, CONFIG_RB_HOSTNAME);

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &onEvent, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &onEvent, nullptr));

    wifi_config_t config{};
    std::strncpy(reinterpret_cast<char*>(config.sta.ssid), CONFIG_RB_WIFI_SSID, sizeof(config.sta.ssid));
    std::strncpy(reinterpret_cast<char*>(config.sta.password), CONFIG_RB_WIFI_PASSWORD, sizeof(config.sta.password));
    config.sta.threshold.authmode = std::strlen(CONFIG_RB_WIFI_PASSWORD) == 0 ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    config.sta.pmf_cfg.capable = true;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    // HomeKit needs low latency; modem sleep adds 100+ ms to every request.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(kTag, "connecting to '%s'", CONFIG_RB_WIFI_SSID);
    const EventBits_t bits = xEventGroupWaitBits(gEvents, kConnectedBit, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeoutMs));
    if ((bits & kConnectedBit) == 0) {
        return fail(ErrorCode::Timeout, std::format("not connected to '{}' yet, still trying", CONFIG_RB_WIFI_SSID));
    }
    return {};
}

std::string ipAddress()
{
    esp_netif_ip_info_t info{};
    if (gNetif == nullptr || esp_netif_get_ip_info(gNetif, &info) != ESP_OK || info.ip.addr == 0) {
        return {};
    }
    char buf[16];
    esp_ip4addr_ntoa(&info.ip, buf, sizeof(buf));
    return buf;
}

int rssi()
{
    int value = 0;
    return esp_wifi_sta_get_rssi(&value) == ESP_OK ? value : 0;
}

} // namespace rb::wifi
