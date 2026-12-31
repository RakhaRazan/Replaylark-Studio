#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

namespace replaylark::bridge {

struct RpcResult {
    bool ok = true;
    nlohmann::json payload = nlohmann::json::object();
    std::string error_code;
    std::string error_message;

    static RpcResult success(nlohmann::json result = nlohmann::json::object()) {
        RpcResult r;
        r.ok = true;
        r.payload = std::move(result);
        return r;
    }

    static RpcResult failure(std::string code, std::string message) {
        RpcResult r;
        r.ok = false;
        r.error_code = std::move(code);
        r.error_message = std::move(message);
        return r;
    }
};

using RpcHandler = std::function<RpcResult(const nlohmann::json& params)>;

// Thread-safe JSON-RPC 2.0-style dispatcher for Replaylark v2.0 WebView2 bridge.
// Request:  { "id": number, "method": string, "params": object }
// Response: { "id": number, "ok": boolean, "result"?: object, "error"?: { "code": string, "message": string } }
// Push:     { "event": string, "payload": object }
class RpcDispatcher {
public:
    RpcDispatcher() = default;

    void registerMethod(const std::string& method, RpcHandler handler);
    bool hasMethod(const std::string& method) const;

    // Parses a UTF-8 JSON request, invokes the registered handler, and returns the serialized JSON response.
    std::string dispatchJson(const std::string& raw_request_utf8) const;

    // Builds a push event envelope JSON string for high-frequency telemetry or host events.
    static std::string makePushEventJson(
        const std::string& event_name,
        const nlohmann::json& payload
    );

private:
    static std::string makeErrorResponse(
        const nlohmann::json& id_val,
        const std::string& code,
        const std::string& message
    );

    mutable std::mutex mutex_;
    std::unordered_map<std::string, RpcHandler> handlers_;
};

} // namespace replaylark::bridge
