#include "web_api.hpp"

#include <algorithm>
#include <format>
#include <ranges>
#include <string_view>
#include <vector>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "homekit_bridge.hpp"
#include "redbridge/json.hpp"
#include "sdkconfig.h"
#include "wifi.hpp"

extern const char kIndexGzStart[] asm("_binary_index_html_gz_start");
extern const char kIndexGzEnd[] asm("_binary_index_html_gz_end");

namespace rb {
namespace {

constexpr const char* kTag = "web";
constexpr std::size_t kMaxBodyBytes = 64 * 1024;
constexpr std::uint32_t kDefaultLearnTimeoutMs = 10'000;
constexpr std::uint32_t kMaxLearnTimeoutMs = 20'000;

using json::Ptr;

const char* httpStatus(ErrorCode code)
{
    switch (code) {
    case ErrorCode::InvalidArgument:
    case ErrorCode::Malformed: return "400 Bad Request";
    case ErrorCode::NotFound: return "404 Not Found";
    case ErrorCode::Conflict: return "409 Conflict";
    case ErrorCode::Timeout: return "408 Request Timeout";
    case ErrorCode::Busy: return "503 Service Unavailable";
    case ErrorCode::Io: return "500 Internal Server Error";
    }
    return "500 Internal Server Error";
}

esp_err_t sendJson(httpd_req_t* req, const cJSON& body, const char* status = "200 OK")
{
    const std::string text = json::print(body);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
}

esp_err_t sendError(httpd_req_t* req, const Error& error)
{
    Ptr body(cJSON_CreateObject());
    cJSON* e = cJSON_AddObjectToObject(body.get(), "error");
    cJSON_AddStringToObject(e, "code", std::string(toString(error.code)).c_str());
    cJSON_AddStringToObject(e, "message", error.message.c_str());
    return sendJson(req, *body, httpStatus(error.code));
}

esp_err_t sendNoContent(httpd_req_t* req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, nullptr, 0);
}

Result<Ptr> readBody(httpd_req_t* req)
{
    if (req->content_len > kMaxBodyBytes) {
        return fail(ErrorCode::InvalidArgument, std::format("body is larger than {} KB", kMaxBodyBytes / 1024));
    }
    std::string body(req->content_len, '\0');
    std::size_t received = 0;
    while (received < body.size()) {
        const int n = httpd_req_recv(req, body.data() + received, body.size() - received);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            return fail(ErrorCode::Io, "connection closed while reading the body");
        }
        received += static_cast<std::size_t>(n);
    }
    if (body.empty()) {
        return Ptr(cJSON_CreateObject());
    }
    return json::parse(body);
}

/// "/api/devices/abc/commands?x=1" → {"devices", "abc", "commands"}
std::vector<std::string> pathSegments(std::string_view uri)
{
    uri = uri.substr(0, uri.find('?'));
    if (uri.starts_with("/api/")) {
        uri.remove_prefix(5);
    }
    std::vector<std::string> out;
    for (const auto part : std::views::split(uri, '/')) {
        if (!part.empty()) {
            out.emplace_back(part.begin(), part.end());
        }
    }
    return out;
}

const cJSON* field(const cJSON& obj, const char* key)
{
    return cJSON_GetObjectItemCaseSensitive(&obj, key);
}

Result<std::string> requireString(const cJSON& obj, const char* key)
{
    const cJSON* item = field(obj, key);
    if (!cJSON_IsString(item)) {
        return fail(ErrorCode::InvalidArgument, std::format("'{}' must be a string", key));
    }
    return std::string(item->valuestring);
}

Ptr typesJson()
{
    Ptr root(cJSON_CreateArray());
    for (const auto type : {AccessoryType::Fan, AccessoryType::AirConditioner, AccessoryType::Television,
                            AccessoryType::Light, AccessoryType::Switch, AccessoryType::WindowCovering}) {
        cJSON* t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "key", std::string(toKey(type)).c_str());
        cJSON* actions = cJSON_AddArrayToObject(t, "actions");
        for (const ActionSpec& spec : actionsFor(type)) {
            cJSON* a = cJSON_CreateObject();
            cJSON_AddStringToObject(a, "key", std::string(spec.key).c_str());
            cJSON_AddStringToObject(a, "label", std::string(spec.label).c_str());
            cJSON_AddStringToObject(a, "kind", spec.kind == ActionKind::Level ? "level" : "trigger");
            if (spec.kind == ActionKind::Level) {
                cJSON_AddStringToObject(a, "unit", std::string(spec.level.unit).c_str());
                cJSON_AddNumberToObject(a, "min", spec.level.min);
                cJSON_AddNumberToObject(a, "max", spec.level.max);
                cJSON* defaults = cJSON_AddArrayToObject(a, "defaults");
                for (const int v : spec.level.defaults) {
                    cJSON_AddItemToArray(defaults, cJSON_CreateNumber(v));
                }
            }
            cJSON_AddItemToArray(actions, a);
        }
        cJSON_AddItemToArray(root.get(), t);
    }
    return root;
}

/// Strong validator for the embedded page: FNV-1a of its bytes, computed once.
const std::string& indexEtag()
{
    static const std::string etag = [] {
        std::uint32_t h = 2166136261U;
        for (const char* p = kIndexGzStart; p != kIndexGzEnd; ++p) {
            h = (h ^ static_cast<std::uint8_t>(*p)) * 16777619U;
        }
        return std::format("\"{:08x}\"", h);
    }();
    return etag;
}

enum class Detail : std::uint8_t {
    Summary, ///< For lists: drops raw IR timings, which can be hundreds of numbers per button.
    Full,
};

/// Device JSON plus fields only the UI needs.
Ptr deviceJson(const Device& d, Detail detail = Detail::Full)
{
    Ptr obj = json::toJson(d);
    cJSON_AddNumberToObject(obj.get(), "boundActions", static_cast<double>(d.boundActionCount()));
    cJSON_AddNumberToObject(obj.get(), "totalActions", static_cast<double>(actionsFor(d.type).size()));
    // Annotate commands with the actions that use them.
    cJSON* commands = cJSON_GetObjectItemCaseSensitive(obj.get(), "commands");
    cJSON* c = nullptr;
    cJSON_ArrayForEach(c, commands)
    {
        cJSON* usedBy = cJSON_AddArrayToObject(c, "usedBy");
        for (const std::string_view label : d.actionsUsing(cJSON_GetObjectItem(c, "id")->valuestring)) {
            cJSON_AddItemToArray(usedBy, cJSON_CreateString(std::string(label).c_str()));
        }
        cJSON* signal = cJSON_GetObjectItem(c, "signal");
        if (cJSON* timings = cJSON_GetObjectItem(signal, "timings"); timings != nullptr) {
            cJSON_AddNumberToObject(signal, "length", cJSON_GetArraySize(timings));
            if (detail == Detail::Summary) {
                cJSON_DeleteItemFromObject(signal, "timings");
            }
        }
    }
    return obj;
}

esp_err_t respond(httpd_req_t* req, const Result<Device>& r, const char* status = "200 OK")
{
    return r ? sendJson(req, *deviceJson(*r), status) : sendError(req, r.error());
}

} // namespace

Result<std::unique_ptr<WebApi>> WebApi::start(DeviceRegistry& registry, ir::IrLearner& learner, Hardware hardware)
{
    std::unique_ptr<WebApi> api(new WebApi(registry, learner, hardware));

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.ctrl_port = 32770; // HAP's server uses the default
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.max_uri_handlers = 8;
    config.max_open_sockets = 4;
    config.stack_size = 8192;
    config.lru_purge_enable = true;
    if (const esp_err_t err = httpd_start(&api->server_, &config); err != ESP_OK) {
        return fail(ErrorCode::Io, std::format("httpd_start: {}", esp_err_to_name(err)));
    }

    const httpd_uri_t index{.uri = "/", .method = HTTP_GET, .handler = &WebApi::onIndex, .user_ctx = api.get()};
    httpd_register_uri_handler(api->server_, &index);
    for (const httpd_method_t method : {HTTP_GET, HTTP_POST, HTTP_PUT, HTTP_PATCH, HTTP_DELETE}) {
        const httpd_uri_t uri{.uri = "/api/*", .method = method, .handler = &WebApi::onApi, .user_ctx = api.get()};
        httpd_register_uri_handler(api->server_, &uri);
    }
    ESP_LOGI(kTag, "web UI on http://%s.local/", CONFIG_RB_HOSTNAME);
    return api;
}

WebApi::WebApi(DeviceRegistry& registry, ir::IrLearner& learner, Hardware hardware)
    : registry_(registry), learner_(learner), hardware_(hardware)
{
}

WebApi::~WebApi()
{
    if (server_ != nullptr) {
        httpd_stop(server_);
    }
}

esp_err_t WebApi::onIndex(httpd_req_t* req)
{
    // Revalidate every load, but answer with an empty 304 when the page has not changed.
    char ifNoneMatch[16] = {};
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", ifNoneMatch, sizeof(ifNoneMatch)) == ESP_OK &&
        indexEtag() == ifNoneMatch) {
        httpd_resp_set_status(req, "304 Not Modified");
        return httpd_resp_send(req, nullptr, 0);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "ETag", indexEtag().c_str());
    return httpd_resp_send(req, kIndexGzStart, kIndexGzEnd - kIndexGzStart);
}

esp_err_t WebApi::onApi(httpd_req_t* req)
{
    return static_cast<WebApi*>(req->user_ctx)->route(req);
}

esp_err_t WebApi::route(httpd_req_t* req)
{
    const auto seg = pathSegments(req->uri);
    const auto method = static_cast<httpd_method_t>(req->method);
    const auto is = [&](httpd_method_t m, std::initializer_list<std::string_view> pattern) {
        if (method != m || seg.size() != pattern.size()) {
            return false;
        }
        return std::ranges::equal(seg, pattern, [](const std::string& s, std::string_view p) { return p == "*" || s == p; });
    };

    // ---- bridge & metadata ----
    if (is(HTTP_GET, {"bridge"})) {
        Ptr body(cJSON_CreateObject());
        cJSON_AddStringToObject(body.get(), "name", CONFIG_RB_BRIDGE_NAME);
        cJSON_AddStringToObject(body.get(), "firmware", esp_app_get_description()->version);
        cJSON_AddStringToObject(body.get(), "hostname", CONFIG_RB_HOSTNAME);
        cJSON_AddStringToObject(body.get(), "ip", wifi::ipAddress().c_str());
        cJSON_AddNumberToObject(body.get(), "rssi", wifi::rssi());
        cJSON_AddNumberToObject(body.get(), "freeHeap", esp_get_free_heap_size());
        cJSON_AddNumberToObject(body.get(), "rxGpio", hardware_.rxGpio);
        cJSON_AddNumberToObject(body.get(), "txGpio", hardware_.txGpio);
        cJSON* hk = cJSON_AddObjectToObject(body.get(), "homekit");
        HomeKitBridge* bridge = homekit_.load();
        cJSON_AddBoolToObject(hk, "running", bridge != nullptr);
        if (bridge != nullptr) {
            const int paired = bridge->pairedControllers();
            cJSON_AddNumberToObject(hk, "pairedControllers", paired);
            // Anyone on the LAN can read this API, so only reveal the code while there is
            // nothing to protect yet. Once paired, it is in the serial log only.
            if (paired == 0) {
                cJSON_AddStringToObject(hk, "setupCode", bridge->setupCode().c_str());
                cJSON_AddStringToObject(hk, "setupPayload", bridge->setupPayload().c_str());
            }
        }
        return sendJson(req, *body);
    }
    if (is(HTTP_GET, {"types"})) {
        return sendJson(req, *typesJson());
    }
    if (is(HTTP_POST, {"ir", "learn"})) {
        auto body = readBody(req);
        if (!body) return sendError(req, body.error());
        std::uint32_t timeout = kDefaultLearnTimeoutMs;
        if (const cJSON* t = field(**body, "timeoutMs"); cJSON_IsNumber(t)) {
            timeout = static_cast<std::uint32_t>(std::clamp(t->valuedouble, 1000.0, double{kMaxLearnTimeoutMs}));
        }
        auto capture = learner_.learn(timeout);
        if (!capture) return sendError(req, capture.error());
        Ptr out(cJSON_CreateObject());
        cJSON_AddItemToObject(out.get(), "signal", json::toJson(capture->signal).release());
        cJSON* frame = cJSON_AddArrayToObject(out.get(), "frame");
        for (const std::uint16_t t : capture->frame) {
            cJSON_AddItemToArray(frame, cJSON_CreateNumber(t));
        }
        cJSON_AddNumberToObject(out.get(), "framesSeen", capture->framesSeen);
        cJSON_AddNumberToObject(out.get(), "framesMatching", capture->framesMatching);
        return sendJson(req, *out);
    }

    // ---- devices ----
    if (is(HTTP_GET, {"devices"})) {
        Ptr list(cJSON_CreateArray());
        for (const Device& d : registry_.list()) {
            cJSON_AddItemToArray(list.get(), deviceJson(d, Detail::Summary).release());
        }
        return sendJson(req, *list);
    }
    if (is(HTTP_POST, {"devices"})) {
        auto body = readBody(req);
        if (!body) return sendError(req, body.error());
        auto name = requireString(**body, "name");
        auto type = requireString(**body, "type");
        if (!name) return sendError(req, name.error());
        if (!type) return sendError(req, type.error());
        const auto accessory = accessoryTypeFromKey(*type);
        if (!accessory) return sendError(req, {ErrorCode::InvalidArgument, std::format("unknown type '{}'", *type)});
        const cJSON* room = field(**body, "room");
        return respond(req, registry_.create(*name, cJSON_IsString(room) ? room->valuestring : "", *accessory),
                       "201 Created");
    }
    if (seg.size() < 2 || seg[0] != "devices") {
        return sendError(req, {ErrorCode::NotFound, "no such endpoint"});
    }
    const DeviceId& id = seg[1];

    if (is(HTTP_GET, {"devices", "*"})) {
        const auto d = registry_.get(id);
        return d ? sendJson(req, *deviceJson(*d)) : sendError(req, {ErrorCode::NotFound, "device not found"});
    }
    if (is(HTTP_DELETE, {"devices", "*"})) {
        const auto r = registry_.remove(id);
        return r ? sendNoContent(req) : sendError(req, r.error());
    }

    auto body = readBody(req);
    if (!body) return sendError(req, body.error());
    const cJSON& in = **body;

    if (is(HTTP_PATCH, {"devices", "*"})) {
        return respond(req, registry_.update(id, [&](Device& d) -> Result<void> {
            if (const cJSON* v = field(in, "name"); cJSON_IsString(v)) d.name = v->valuestring;
            if (const cJSON* v = field(in, "room"); cJSON_IsString(v)) d.room = v->valuestring;
            if (const cJSON* v = field(in, "skipMatchingState"); cJSON_IsBool(v)) d.skipMatchingState = cJSON_IsTrue(v);
            if (const cJSON* v = field(in, "frameRepeat"); cJSON_IsNumber(v)) {
                d.frameRepeat = static_cast<std::uint8_t>(std::clamp(v->valueint, 0, 255));
            }
            if (const cJSON* v = field(in, "actions"); v != nullptr) return json::actionsFromJson(*v, d);
            return {};
        }));
    }
    if (is(HTTP_PUT, {"devices", "*", "state"})) {
        auto state = json::stateFromJson(in);
        if (!state) return sendError(req, state.error());
        return respond(req, registry_.correctState(id, std::move(*state)));
    }
    if (is(HTTP_POST, {"devices", "*", "actions", "*"})) {
        const auto action = actionFromKey(seg[3]);
        if (!action) return sendError(req, {ErrorCode::NotFound, std::format("unknown action '{}'", seg[3])});
        Request request = Trigger{*action};
        if (specOf(*action).kind == ActionKind::Level) {
            const cJSON* v = field(in, "value");
            if (!cJSON_IsNumber(v)) return sendError(req, {ErrorCode::InvalidArgument, "'value' is required"});
            request = SetLevel{*action, v->valueint};
        }
        auto plan = registry_.perform(id, request, DeviceRegistry::Origin::Api);
        if (!plan) return sendError(req, plan.error());
        Ptr out(cJSON_CreateObject());
        cJSON_AddNumberToObject(out.get(), "presses", static_cast<double>(plan->presses.size()));
        cJSON_AddBoolToObject(out.get(), "skipped", plan->skipped);
        if (plan->appliedLevel) cJSON_AddNumberToObject(out.get(), "appliedLevel", *plan->appliedLevel);
        cJSON_AddItemToObject(out.get(), "state", json::toJson(plan->next).release());
        return sendJson(req, *out);
    }
    if (is(HTTP_POST, {"devices", "*", "test"})) {
        auto sequence = json::sequenceFromJson(in);
        if (!sequence) return sendError(req, sequence.error());
        const auto r = registry_.test(id, *sequence); // expand() rejects unknown commands
        return r ? sendNoContent(req) : sendError(req, r.error());
    }
    if (is(HTTP_POST, {"devices", "*", "commands"})) {
        auto name = requireString(in, "name");
        if (!name) return sendError(req, name.error());
        const cJSON* sig = field(in, "signal");
        if (sig == nullptr) return sendError(req, {ErrorCode::InvalidArgument, "'signal' is required"});
        auto signal = json::signalFromJson(*sig);
        if (!signal) return sendError(req, signal.error());
        return respond(req, registry_.update(id, [&](Device& d) -> Result<void> {
            CommandId cid;
            do {
                cid = generateId([] { return esp_random(); });
            } while (d.findCommand(cid) != nullptr);
            d.commands.push_back(IrCommand{.id = cid, .name = *name, .signal = std::move(*signal)});
            return {};
        }), "201 Created");
    }
    if (seg.size() >= 4 && seg[2] == "commands") {
        const CommandId& cid = seg[3];
        if (is(HTTP_PATCH, {"devices", "*", "commands", "*"})) {
            auto name = requireString(in, "name");
            if (!name) return sendError(req, name.error());
            return respond(req, registry_.update(id, [&](Device& d) -> Result<void> {
                IrCommand* c = d.findCommand(cid);
                if (c == nullptr) return fail(ErrorCode::NotFound, "command not found");
                c->name = *name;
                return {};
            }));
        }
        if (is(HTTP_DELETE, {"devices", "*", "commands", "*"})) {
            return respond(req, registry_.update(id, [&](Device& d) -> Result<void> {
                if (d.findCommand(cid) == nullptr) return fail(ErrorCode::NotFound, "command not found");
                if (const auto users = d.actionsUsing(cid); !users.empty()) {
                    return fail(ErrorCode::Conflict, std::format("used by {}; reassign those actions first", users.front()));
                }
                std::erase_if(d.commands, [&](const IrCommand& c) { return c.id == cid; });
                return {};
            }));
        }
        if (is(HTTP_POST, {"devices", "*", "commands", "*", "send"})) {
            const auto r = registry_.test(id, Sequence{{Step{.command = cid, .repeat = 1, .waitMs = 0}}});
            return r ? sendNoContent(req) : sendError(req, r.error());
        }
    }
    return sendError(req, {ErrorCode::NotFound, "no such endpoint"});
}

} // namespace rb
