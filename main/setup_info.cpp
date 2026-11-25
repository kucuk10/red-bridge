#include "setup_info.hpp"

#include <algorithm>
#include <format>

#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"

namespace rb {
namespace {

constexpr const char* kTag = "setup";
constexpr const char* kNamespace = "redbridge";
constexpr const char* kCodeKey = "setup_code";
constexpr const char* kIdKey = "setup_id";

struct NvsHandle {
    nvs_handle_t handle = 0;
    ~NvsHandle()
    {
        if (handle != 0) {
            nvs_close(handle);
        }
    }
};

std::string readString(nvs_handle_t h, const char* key)
{
    std::size_t len = 0;
    if (nvs_get_str(h, key, nullptr, &len) != ESP_OK || len == 0) {
        return {};
    }
    std::string value(len, '\0');
    if (nvs_get_str(h, key, value.data(), &len) != ESP_OK) {
        return {};
    }
    value.resize(len - 1); // drop the terminator
    return value;
}

std::string randomCode()
{
    std::string digits;
    do {
        digits = std::format("{:08}", esp_random() % 100'000'000U);
    } while (isTrivialSetupCode(digits));
    return std::format("{}-{}-{}", digits.substr(0, 3), digits.substr(3, 2), digits.substr(5, 3));
}

std::string randomId()
{
    static constexpr std::string_view kChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    std::string id(4, '\0');
    for (char& c : id) {
        c = kChars[esp_random() % kChars.size()];
    }
    return id;
}

} // namespace

bool isTrivialSetupCode(const std::string& digits)
{
    const bool allSame = std::ranges::all_of(digits, [&](char c) { return c == digits.front(); });
    return allSame || digits == "12345678" || digits == "87654321";
}

Result<SetupInfo> loadOrCreateSetupInfo()
{
    NvsHandle nvs;
    if (const esp_err_t err = nvs_open(kNamespace, NVS_READWRITE, &nvs.handle); err != ESP_OK) {
        return fail(ErrorCode::Io, std::format("nvs_open: {}", esp_err_to_name(err)));
    }
    SetupInfo info{readString(nvs.handle, kCodeKey), readString(nvs.handle, kIdKey)};
    if (!info.code.empty() && info.id.size() == 4) {
        return info;
    }

    info = {randomCode(), randomId()};
    if (nvs_set_str(nvs.handle, kCodeKey, info.code.c_str()) != ESP_OK ||
        nvs_set_str(nvs.handle, kIdKey, info.id.c_str()) != ESP_OK || nvs_commit(nvs.handle) != ESP_OK) {
        return fail(ErrorCode::Io, "could not store the HomeKit setup code");
    }
    ESP_LOGI(kTag, "generated a new HomeKit setup code");
    return info;
}

} // namespace rb
