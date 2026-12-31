#pragma once

#include "effects/EffectDescriptor.hpp"
#include "effects/KeyframeCurve.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <unordered_map>
#include <vector>

namespace replaylark::effects {

struct EffectInstance {
    std::string instance_id;
    std::string effect_id;
    bool enabled = true;
    Ticks90k start_ticks = 0; // Clip-local start ticks
    Ticks90k end_ticks = -1;  // Clip-local end ticks (-1 = full clip duration)
    std::unordered_map<std::string, nlohmann::json> params;
    std::unordered_map<std::string, KeyframeCurve> curves;

    bool isActiveAt(Ticks90k clip_local_ticks) const noexcept {
        if (!enabled) return false;
        if (clip_local_ticks < start_ticks) return false;
        if (end_ticks >= 0 && clip_local_ticks >= end_ticks) return false;
        return true;
    }

    void resetToDefaults();
    void shiftOnLeftTrim(Ticks90k delta_ticks) noexcept;

    nlohmann::json toJson() const;
    static EffectInstance fromJson(const nlohmann::json& j);
};

// Flat ordered per-clip EffectStack (no Blueprint VM bloat).
class EffectStack {
public:
    EffectStack() = default;

    bool empty() const noexcept { return instances_.empty(); }
    size_t size() const noexcept { return instances_.size(); }
    const std::vector<EffectInstance>& instances() const noexcept { return instances_; }
    std::vector<EffectInstance>& mutableInstances() noexcept { return instances_; }

    EffectInstance* addEffect(const std::string& effect_id);
    bool removeEffect(const std::string& instance_id);
    bool reorder(const std::vector<std::string>& ordered_instance_ids);

    EffectInstance* findById(const std::string& instance_id) noexcept;
    const EffectInstance* findById(const std::string& instance_id) const noexcept;

    bool setEnabled(const std::string& instance_id, bool enabled) noexcept;
    bool resetToDefaults(const std::string& instance_id);
    void resetAllToDefaults();

    // Evaluates a numeric parameter at clip_local_ticks: uses KeyframeCurve if non-empty,
    // otherwise falls back to static param value or descriptor default.
    static double evaluateParam(
        const EffectInstance& instance,
        const std::string& param_id,
        Ticks90k clip_local_ticks
    ) noexcept;

    // Anchors clip-local effect ranges and keyframe timestamps when left-trimming by delta_ticks.
    void shiftOnLeftTrim(Ticks90k delta_ticks) noexcept;

    nlohmann::json toJson() const;
    static EffectStack fromJson(const nlohmann::json& j);

private:
    std::string generateUniqueInstanceId(const std::string& effect_id) const;

    std::vector<EffectInstance> instances_;
};

} // namespace replaylark::effects
