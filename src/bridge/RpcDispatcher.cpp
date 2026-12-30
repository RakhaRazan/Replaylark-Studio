#include "bridge/RpcDispatcher.hpp"

#include <exception>

namespace replaylark::bridge {

void RpcDispatcher::registerMethod(const std::string& method, RpcHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    handlers_[method] = std::move(handler);
}

bool RpcDispatcher::hasMethod(const std::string& method) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return handlers_.find(method) != handlers_.end();
}

std::string RpcDispatcher::makeErrorResponse(
    const nlohmann::json& id_val,
    const std::string& code,
    const std::string& message
) {
    nlohmann::json resp = {
        {"id", id_val},
        {"ok", false},
        {"error", {
            {"code", code},
            {"message", message}
        }}
    };
    return resp.dump();
}

std::string RpcDispatcher::dispatchJson(const std::string& raw_request_utf8) const {
    nlohmann::json req;
    try {
        req = nlohmann::json::parse(raw_request_utf8);
    } catch (const std::exception& ex) {
        return makeErrorResponse(nullptr, "PARSE_ERROR", std::string("Invalid JSON: ") + ex.what());
    }

    if (!req.is_object()) {
        return makeErrorResponse(nullptr, "PARSE_ERROR", "RPC request must be a JSON object");
    }

    if (!req.contains("id") || !req.contains("method") || !req["method"].is_string()) {
        const nlohmann::json id_val = req.contains("id") ? req["id"] : nlohmann::json(nullptr);
        return makeErrorResponse(id_val, "PARSE_ERROR", "Missing required 'id' or string 'method' field");
    }

    const nlohmann::json id_val = req["id"];
    const std::string method = req["method"].get<std::string>();
    const nlohmann::json params =
        (req.contains("params") && req["params"].is_object())
            ? req["params"]
            : nlohmann::json::object();

    RpcHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = handlers_.find(method);
        if (it == handlers_.end()) {
            return makeErrorResponse(id_val, "METHOD_NOT_FOUND", "Unknown RPC method: " + method);
        }
        handler = it->second;
    }

    try {
        const RpcResult res = handler(params);
        if (!res.ok) {
            return makeErrorResponse(
                id_val,
                res.error_code.empty() ? "INTERNAL_ERROR" : res.error_code,
                res.error_message.empty() ? "RPC handler failed" : res.error_message
            );
        }

        nlohmann::json resp = {
            {"id", id_val},
            {"ok", true},
            {"result", res.payload.is_null() ? nlohmann::json::object() : res.payload}
        };
        return resp.dump();
    } catch (const std::exception& ex) {
        return makeErrorResponse(id_val, "INTERNAL_ERROR", ex.what());
    } catch (...) {
        return makeErrorResponse(id_val, "INTERNAL_ERROR", "Unknown native exception");
    }
}

std::string RpcDispatcher::makePushEventJson(
    const std::string& event_name,
    const nlohmann::json& payload
) {
    nlohmann::json env = {
        {"event", event_name},
        {"payload", payload.is_null() ? nlohmann::json::object() : payload}
    };
    return env.dump();
}

} // namespace replaylark::bridge
