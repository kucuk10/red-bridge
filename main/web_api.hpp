#pragma once

#include <atomic>
#include <memory>

#include "device_registry.hpp"
#include "esp_http_server.h"
#include "ir/ir_learner.hpp"

namespace rb {

class HomeKitBridge;

/// HTTP server for the setup UI: serves the page at / and a JSON API under /api.
///
///   GET    /api/bridge                              bridge status, setup code, hardware
///   GET    /api/types                               device types and their actions
///   GET    /api/devices                             all devices
///   POST   /api/devices                             {name, room, type}
///   GET    /api/devices/{id}
///   PATCH  /api/devices/{id}                        {name?, room?, skipMatchingState?, frameRepeat?, actions?}
///   DELETE /api/devices/{id}
///   PUT    /api/devices/{id}/state                  correct the assumed state, sends nothing
///   POST   /api/devices/{id}/actions/{action}       {value?} run an action as HomeKit would
///   POST   /api/devices/{id}/test                   {steps} send a sequence without changing state
///   POST   /api/devices/{id}/commands               {name, signal} add a scanned command
///   PATCH  /api/devices/{id}/commands/{cmd}         {name}
///   DELETE /api/devices/{id}/commands/{cmd}         409 while an action uses it
///   POST   /api/devices/{id}/commands/{cmd}/send
///   POST   /api/ir/learn                            {timeoutMs?} wait for one button press
class WebApi {
public:
    struct Hardware {
        int rxGpio;
        int txGpio;
    };

    [[nodiscard]] static Result<std::unique_ptr<WebApi>> start(DeviceRegistry& registry, ir::IrLearner& learner,
                                                               Hardware hardware);
    ~WebApi();

    WebApi(const WebApi&) = delete;
    WebApi& operator=(const WebApi&) = delete;

    /// HomeKit starts after the web server, and may fail; the API reports it as unavailable until set.
    void setHomeKit(HomeKitBridge* bridge) { homekit_.store(bridge); }

private:
    WebApi(DeviceRegistry& registry, ir::IrLearner& learner, Hardware hardware);
    static esp_err_t onApi(httpd_req_t* req);
    static esp_err_t onIndex(httpd_req_t* req);
    esp_err_t route(httpd_req_t* req);

    DeviceRegistry& registry_;
    ir::IrLearner& learner_;
    Hardware hardware_;
    std::atomic<HomeKitBridge*> homekit_{nullptr}; // set from app_main, read by the httpd task
    httpd_handle_t server_ = nullptr;
};

} // namespace rb
