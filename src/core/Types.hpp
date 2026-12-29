#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace replaylark {

enum class ErrorCode : int {
    Ok = 0,
    InvalidArgument,
    NotFound,
    ModelNotFound,
    AccessDenied,
    IoError,
    ParseError,
    OutOfDiskSpace,
    HardwareError,
    AlreadyRunning,
    InternalError
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool isOk() const noexcept { return code == ErrorCode::Ok; }
};

template <typename T>
class Result {
public:
    static Result success(T value) {
        Result r;
        r.value_ = std::move(value);
        return r;
    }

    static Result failure(ErrorCode code, std::string message) {
        Result r;
        r.error_ = Error{code, std::move(message)};
        return r;
    }

    bool ok() const noexcept { return value_.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    const T& value() const& { return *value_; }
    T& value() & { return *value_; }
    T&& value() && { return std::move(*value_); }

    const Error& error() const noexcept { return error_; }

private:
    std::optional<T> value_;
    Error error_;
};

template <>
class Result<void> {
public:
    static Result success() {
        Result r;
        r.ok_ = true;
        return r;
    }

    static Result failure(ErrorCode code, std::string message) {
        Result r;
        r.ok_ = false;
        r.error_ = Error{code, std::move(message)};
        return r;
    }

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const Error& error() const noexcept { return error_; }

private:
    bool ok_ = false;
    Error error_;
};

using TimecodeMs = int64_t;

struct FramePts {
    int64_t pts = 0;
    int64_t dts = 0;
    TimecodeMs time_ms = 0;
    int64_t frame_number = 0;
    bool is_keyframe = false;
};

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

struct Mat3x3 {
    std::array<float, 9> m = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };

    static Mat3x3 identity() noexcept { return Mat3x3{}; }
};

enum class HardwareTier : int {
    Tier0_LegacyCpu = 0,
    Tier1_Universal2015 = 1,
    Tier2_ModernGpu = 2
};

inline const char* hardwareTierToString(HardwareTier tier) noexcept {
    switch (tier) {
        case HardwareTier::Tier0_LegacyCpu: return "tier0";
        case HardwareTier::Tier1_Universal2015: return "tier1";
        case HardwareTier::Tier2_ModernGpu: return "tier2";
    }
    return "tier0";
}

struct WindowRect {
    int x = 80;
    int y = 60;
    int width = 1440;
    int height = 900;
    bool maximized = false;
};

enum class UnitSystem : int {
    Metric = 0,
    Imperial = 1
};

} // namespace replaylark
