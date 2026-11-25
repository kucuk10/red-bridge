#include "device_store.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <format>
#include <memory>
#include <sys/stat.h>

#include "esp_littlefs.h"
#include "esp_log.h"
#include "redbridge/json.hpp"

namespace rb {
namespace {

constexpr const char* kTag = "store";
constexpr const char* kMountPoint = "/data";
constexpr const char* kPartition = "storage";
constexpr const char* kDeviceDir = "/data/devices";
constexpr std::string_view kExtension = ".json";
constexpr long kMaxFileSize = 256 * 1024;

struct FileCloser {
    void operator()(std::FILE* f) const { std::fclose(f); }
};
using File = std::unique_ptr<std::FILE, FileCloser>;

Error ioError(std::string_view what, const std::string& path)
{
    return Error{ErrorCode::Io, std::format("{} {}: {}", what, path, std::strerror(errno))};
}

Result<std::string> readFile(const std::string& path)
{
    File f(std::fopen(path.c_str(), "rb"));
    if (!f) {
        return std::unexpected(ioError("open", path));
    }
    std::fseek(f.get(), 0, SEEK_END);
    const long size = std::ftell(f.get());
    std::fseek(f.get(), 0, SEEK_SET);
    if (size < 0 || size > kMaxFileSize) {
        return fail(ErrorCode::Io, std::format("{} has an unexpected size", path));
    }
    std::string text(static_cast<std::size_t>(size), '\0');
    if (std::fread(text.data(), 1, text.size(), f.get()) != text.size()) {
        return std::unexpected(ioError("read", path));
    }
    return text;
}

} // namespace

Result<DeviceStore> DeviceStore::mount()
{
    esp_vfs_littlefs_conf_t conf{};
    conf.base_path = kMountPoint;
    conf.partition_label = kPartition;
    conf.format_if_mount_failed = true;
    if (const esp_err_t err = esp_vfs_littlefs_register(&conf); err != ESP_OK) {
        return fail(ErrorCode::Io, std::format("mount LittleFS: {}", esp_err_to_name(err)));
    }
    if (::mkdir(kDeviceDir, 0755) != 0 && errno != EEXIST) {
        return std::unexpected(ioError("mkdir", kDeviceDir));
    }
    std::size_t total = 0;
    std::size_t used = 0;
    esp_littlefs_info(kPartition, &total, &used);
    ESP_LOGI(kTag, "storage mounted, %u of %u KB used", static_cast<unsigned>(used / 1024),
             static_cast<unsigned>(total / 1024));
    return DeviceStore{};
}

std::string DeviceStore::pathFor(const DeviceId& id)
{
    return std::format("{}/{}{}", kDeviceDir, id, kExtension);
}

std::vector<Device> DeviceStore::loadAll() const
{
    std::vector<Device> devices;
    std::unique_ptr<DIR, decltype(&::closedir)> dir(::opendir(kDeviceDir), &::closedir);
    if (!dir) {
        ESP_LOGE(kTag, "cannot open %s: %s", kDeviceDir, std::strerror(errno));
        return devices;
    }
    while (const dirent* entry = ::readdir(dir.get())) {
        const std::string_view name(entry->d_name);
        if (!name.ends_with(kExtension)) {
            continue; // includes leftover .tmp files from an interrupted save
        }
        const std::string path = std::format("{}/{}", kDeviceDir, name);
        auto text = readFile(path);
        if (!text) {
            ESP_LOGE(kTag, "%s", text.error().message.c_str());
            continue;
        }
        auto root = json::parse(*text);
        auto device = root ? json::deviceFromJson(**root) : Result<Device>(std::unexpected(root.error()));
        if (!device) {
            ESP_LOGE(kTag, "skipping %s: %s", path.c_str(), device.error().message.c_str());
            continue;
        }
        devices.push_back(std::move(*device));
    }
    ESP_LOGI(kTag, "loaded %u devices", static_cast<unsigned>(devices.size()));
    return devices;
}

Result<void> DeviceStore::save(const Device& device) const
{
    const std::string path = pathFor(device.id);
    const std::string tmp = path + ".tmp";
    const std::string text = json::print(*json::toJson(device));
    {
        File f(std::fopen(tmp.c_str(), "wb"));
        if (!f) {
            return std::unexpected(ioError("create", tmp));
        }
        if (std::fwrite(text.data(), 1, text.size(), f.get()) != text.size() || std::fflush(f.get()) != 0) {
            return std::unexpected(ioError("write", tmp));
        }
    }
    // LittleFS renames atomically, replacing the old file.
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return std::unexpected(ioError("rename", tmp));
    }
    return {};
}

Result<void> DeviceStore::remove(const DeviceId& id) const
{
    const std::string path = pathFor(id);
    if (std::remove(path.c_str()) != 0 && errno != ENOENT) {
        return std::unexpected(ioError("remove", path));
    }
    return {};
}

} // namespace rb
