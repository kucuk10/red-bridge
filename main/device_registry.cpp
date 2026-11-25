#include "device_registry.hpp"

#include <algorithm>
#include <format>

#include "esp_log.h"

namespace rb {
namespace {

constexpr const char* kTag = "registry";
constexpr std::uint64_t kStateFlushDelayUs = 5'000'000;
constexpr std::size_t kMaxDevices = 32;

std::string jobLabel(const Device& d, const Request& request)
{
    const auto what = std::visit(
        [](const auto& r) -> std::string {
            using T = std::decay_t<decltype(r)>;
            if constexpr (std::is_same_v<T, SetPower>) {
                return r.on ? "on" : "off";
            } else if constexpr (std::is_same_v<T, Trigger>) {
                return std::string(specOf(r.action).label);
            } else {
                return std::format("{} {}", specOf(r.action).label, r.value);
            }
        },
        request);
    return std::format("{}: {}", d.name, what);
}

} // namespace

DeviceRegistry::DeviceRegistry(DeviceStore store, IrExecutor& executor, RandomSource random)
    : store_(std::move(store)), executor_(executor), random_(std::move(random))
{
    const esp_timer_create_args_t args{
        .callback = &DeviceRegistry::onFlushTimer,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "state_flush",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &flushTimer_));
}

DeviceRegistry::~DeviceRegistry()
{
    esp_timer_stop(flushTimer_);
    esp_timer_delete(flushTimer_);
    flushState();
}

void DeviceRegistry::load()
{
    std::lock_guard lock(mutex_);
    devices_ = store_.loadAll();
    std::ranges::sort(devices_, {}, &Device::name);
}

void DeviceRegistry::addListener(Listener listener)
{
    listeners_.push_back(std::move(listener));
}

std::vector<Device> DeviceRegistry::list() const
{
    std::lock_guard lock(mutex_);
    return devices_;
}

std::optional<Device> DeviceRegistry::get(const DeviceId& id) const
{
    std::lock_guard lock(mutex_);
    const auto it = std::ranges::find(devices_, id, &Device::id);
    return it == devices_.end() ? std::nullopt : std::optional{*it};
}

Device* DeviceRegistry::find(const DeviceId& id)
{
    const auto it = std::ranges::find(devices_, id, &Device::id);
    return it == devices_.end() ? nullptr : &*it;
}

void DeviceRegistry::notify(Change change, const Device& device) const
{
    for (const Listener& listener : listeners_) {
        listener(change, device);
    }
}

Result<Device> DeviceRegistry::create(std::string name, std::string room, AccessoryType type)
{
    Device d;
    d.name = std::move(name);
    d.room = std::move(room);
    d.type = type;
    {
        std::lock_guard lock(mutex_);
        if (devices_.size() >= kMaxDevices) {
            return fail(ErrorCode::Conflict, std::format("RedBridge supports up to {} devices", kMaxDevices));
        }
        do {
            d.id = generateId(random_);
        } while (find(d.id) != nullptr);
        if (auto r = validate(d); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = store_.save(d); !r) {
            return std::unexpected(r.error());
        }
        devices_.push_back(d);
    }
    ESP_LOGI(kTag, "created %s '%s'", d.id.c_str(), d.name.c_str());
    notify(Change::Added, d);
    return d;
}

Result<Device> DeviceRegistry::update(const DeviceId& id, const Edit& edit)
{
    Device updated;
    {
        std::lock_guard lock(mutex_);
        Device* current = find(id);
        if (current == nullptr) {
            return fail(ErrorCode::NotFound, std::format("device '{}' does not exist", id));
        }
        updated = *current;
        if (auto r = edit(updated); !r) {
            return std::unexpected(r.error());
        }
        if (updated.id != current->id || updated.type != current->type) {
            return fail(ErrorCode::InvalidArgument, "a device's id and type cannot change");
        }
        if (auto r = validate(updated); !r) {
            return std::unexpected(r.error());
        }
        if (auto r = store_.save(updated); !r) {
            return std::unexpected(r.error());
        }
        *current = updated;
        dirty_.erase(id); // just saved, state included
    }
    notify(Change::Updated, updated);
    return updated;
}

Result<void> DeviceRegistry::remove(const DeviceId& id)
{
    Device removed;
    {
        std::lock_guard lock(mutex_);
        const auto it = std::ranges::find(devices_, id, &Device::id);
        if (it == devices_.end()) {
            return fail(ErrorCode::NotFound, std::format("device '{}' does not exist", id));
        }
        if (auto r = store_.remove(id); !r) {
            return r;
        }
        removed = std::move(*it);
        devices_.erase(it);
        dirty_.erase(id);
    }
    ESP_LOGI(kTag, "removed %s '%s'", removed.id.c_str(), removed.name.c_str());
    notify(Change::Removed, removed);
    return {};
}

Result<Plan> DeviceRegistry::perform(const DeviceId& id, const Request& request, Origin origin)
{
    Plan result;
    Device snapshot;
    {
        std::lock_guard lock(mutex_);
        Device* d = find(id);
        if (d == nullptr) {
            return fail(ErrorCode::NotFound, std::format("device '{}' does not exist", id));
        }
        auto p = plan(*d, request);
        if (!p) {
            return std::unexpected(p.error());
        }
        // Queue first: if the emitter is backed up, the state must not claim it was sent.
        if (auto r = executor_.submit({.label = jobLabel(*d, request), .presses = p->presses, .frameRepeat = d->frameRepeat});
            !r) {
            return std::unexpected(r.error());
        }
        if (d->state != p->next) {
            d->state = p->next;
            markStateDirty(id);
        }
        result = std::move(*p);
        snapshot = *d;
    }
    if (origin != Origin::HomeKit) {
        notify(Change::StateChanged, snapshot);
    }
    return result;
}

Result<void> DeviceRegistry::test(const DeviceId& id, const Sequence& sequence)
{
    std::lock_guard lock(mutex_);
    const Device* d = find(id);
    if (d == nullptr) {
        return fail(ErrorCode::NotFound, std::format("device '{}' does not exist", id));
    }
    auto presses = expand(*d, sequence);
    if (!presses) {
        return std::unexpected(presses.error());
    }
    return executor_.submit(
        {.label = std::format("{}: test", d->name), .presses = std::move(*presses), .frameRepeat = d->frameRepeat});
}

Result<Device> DeviceRegistry::correctState(const DeviceId& id, AssumedState state)
{
    Device snapshot;
    {
        std::lock_guard lock(mutex_);
        Device* d = find(id);
        if (d == nullptr) {
            return fail(ErrorCode::NotFound, std::format("device '{}' does not exist", id));
        }
        d->state = std::move(state);
        markStateDirty(id);
        snapshot = *d;
    }
    notify(Change::StateChanged, snapshot);
    return snapshot;
}

void DeviceRegistry::markStateDirty(const DeviceId& id)
{
    dirty_.insert(id);
    if (!esp_timer_is_active(flushTimer_)) {
        esp_timer_start_once(flushTimer_, kStateFlushDelayUs);
    }
}

void DeviceRegistry::onFlushTimer(void* arg)
{
    static_cast<DeviceRegistry*>(arg)->flushState();
}

void DeviceRegistry::flushState()
{
    std::lock_guard lock(mutex_);
    for (const DeviceId& id : dirty_) {
        if (const Device* d = find(id)) {
            if (auto r = store_.save(*d); !r) {
                ESP_LOGW(kTag, "could not save state of %s: %s", id.c_str(), r.error().message.c_str());
            }
        }
    }
    dirty_.clear();
}

} // namespace rb
