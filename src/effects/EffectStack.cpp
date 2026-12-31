#include "effects/EffectStack.hpp"

#include <algorithm>

namespace replaylark::effects {

void EffectInstance::resetToDefaults() {
    params.clear();
    curves.clear();
    const EffectDescriptor* desc = EffectRegistry::instance().find(effect_id);
    if (!desc) {
        return;
    }
    for (const auto& p : desc->params) {
        params[p.id] = p.default_val;
    }
}

void EffectInstance::shiftOnLeftTrim(Ticks90k delta_ticks) noexcept {
    if (delta_ticks == 0) {
        return;
    }
    // Left-trimming a clip by +delta_ticks advances the clip start into the source media,
    // so clip-local timestamps shift by -delta_ticks to stay anchored to source frames.
    const Ticks90k shift = -delta_ticks;
    start_ticks += shift;
    if (end_ticks >= 0) {
        end_ticks += shift;
    }
    for (auto& [param_id, curve] : curves) {
        (void)param_id;
        curve.shiftAll(shift);
    }
}

nlohmann::json EffectInstance::toJson() const {
    nlohmann::json params_j = nlohmann::json::object();
    for (const auto& [k, v] : params) {
        params_j[k] = v;
    }
    nlohmann::json curves_j = nlohmann::json::object();
    for (const auto& [k, curve] : curves) {
        if (!curve.empty()) {
            curves_j[k] = curve.toJson();
        }
    }
    return {
        {"instanceId", instance_id},
        {"effectId", effect_id},
        {"enabled", enabled},
        {"startTicks", start_ticks},
        {"endTicks", end_ticks},
        {"params", std::move(params_j)},
        {"curves", std::move(curves_j)}
    };
}

EffectInstance EffectInstance::fromJson(const nlohmann::json& j) {
    EffectInstance inst;
    if (!j.is_object()) {
        return inst;
    }
    inst.instance_id = j.value("instanceId", std::string{});
    inst.effect_id = j.value("effectId", std::string{});
    inst.enabled = j.value("enabled", true);
    inst.start_ticks = j.value("startTicks", Ticks90k{0});
    inst.end_ticks = j.value("endTicks", Ticks90k{-1});

    // Populate defaults first for forward-compatibility with newly added descriptor params.
    if (const EffectDescriptor* desc = EffectRegistry::instance().find(inst.effect_id)) {
        for (const auto& p : desc->params) {
            inst.params[p.id] = p.default_val;
        }
    }

    if (j.contains("params") && j["params"].is_object()) {
        for (const auto& [k, v] : j["params"].items()) {
            inst.params[k] = v;
        }
    }
    if (j.contains("curves") && j["curves"].is_object()) {
        for (const auto& [k, v] : j["curves"].items()) {
            KeyframeCurve c = KeyframeCurve::fromJson(v);
            if (!c.empty()) {
                inst.curves[k] = std::move(c);
            }
        }
    }
    return inst;
}

std::string EffectStack::generateUniqueInstanceId(const std::string& effect_id) const {
    const std::string prefix = effect_id.empty() ? "fx" : ("fx_" + effect_id);
    for (int idx = 1; idx < 1000000; ++idx) {
        const std::string candidate = prefix + "_" + std::to_string(idx);
        if (findById(candidate) == nullptr) {
            return candidate;
        }
    }
    return prefix + "_overflow";
}

EffectInstance* EffectStack::addEffect(const std::string& effect_id) {
    const EffectDescriptor* desc = EffectRegistry::instance().find(effect_id);
    if (!desc) {
        return nullptr;
    }
    EffectInstance inst;
    inst.instance_id = generateUniqueInstanceId(effect_id);
    inst.effect_id = effect_id;
    inst.enabled = true;
    inst.start_ticks = 0;
    inst.end_ticks = -1;
    inst.resetToDefaults();
    instances_.push_back(std::move(inst));
    return &instances_.back();
}

bool EffectStack::removeEffect(const std::string& instance_id) {
    const auto it = std::find_if(
        instances_.begin(),
        instances_.end(),
        [&instance_id](const EffectInstance& inst) {
            return inst.instance_id == instance_id;
        }
    );
    if (it == instances_.end()) {
        return false;
    }
    instances_.erase(it);
    return true;
}

bool EffectStack::reorder(const std::vector<std::string>& ordered_instance_ids) {
    if (ordered_instance_ids.empty() || instances_.empty()) {
        return false;
    }
    std::vector<EffectInstance> reordered;
    reordered.reserve(instances_.size());
    std::vector<bool> used(instances_.size(), false);

    for (const auto& id : ordered_instance_ids) {
        for (size_t i = 0; i < instances_.size(); ++i) {
            if (!used[i] && instances_[i].instance_id == id) {
                reordered.push_back(std::move(instances_[i]));
                used[i] = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < instances_.size(); ++i) {
        if (!used[i]) {
            reordered.push_back(std::move(instances_[i]));
        }
    }
    instances_ = std::move(reordered);
    return true;
}

EffectInstance* EffectStack::findById(const std::string& instance_id) noexcept {
    for (auto& inst : instances_) {
        if (inst.instance_id == instance_id) {
            return &inst;
        }
    }
    return nullptr;
}

const EffectInstance* EffectStack::findById(const std::string& instance_id) const noexcept {
    for (const auto& inst : instances_) {
        if (inst.instance_id == instance_id) {
            return &inst;
        }
    }
    return nullptr;
}

bool EffectStack::setEnabled(const std::string& instance_id, bool enabled) noexcept {
    if (EffectInstance* inst = findById(instance_id)) {
        inst->enabled = enabled;
        return true;
    }
    return false;
}

bool EffectStack::resetToDefaults(const std::string& instance_id) {
    if (EffectInstance* inst = findById(instance_id)) {
        inst->resetToDefaults();
        return true;
    }
    return false;
}

void EffectStack::resetAllToDefaults() {
    for (auto& inst : instances_) {
        inst.resetToDefaults();
    }
}

double EffectStack::evaluateParam(
    const EffectInstance& instance,
    const std::string& param_id,
    Ticks90k clip_local_ticks
) noexcept {
    double fallback = 0.0;
    const auto pit = instance.params.find(param_id);
    if (pit != instance.params.end()) {
        if (pit->second.is_number()) {
            fallback = pit->second.get<double>();
        } else if (pit->second.is_boolean()) {
            fallback = pit->second.get<bool>() ? 1.0 : 0.0;
        }
    } else if (const EffectDescriptor* desc = EffectRegistry::instance().find(instance.effect_id)) {
        if (const ParamDesc* pd = desc->findParam(param_id)) {
            if (pd->default_val.is_number()) {
                fallback = pd->default_val.get<double>();
            } else if (pd->default_val.is_boolean()) {
                fallback = pd->default_val.get<bool>() ? 1.0 : 0.0;
            }
        }
    }

    const auto cit = instance.curves.find(param_id);
    if (cit != instance.curves.end() && !cit->second.empty()) {
        return cit->second.evaluate(clip_local_ticks, fallback);
    }
    return fallback;
}

void EffectStack::shiftOnLeftTrim(Ticks90k delta_ticks) noexcept {
    if (delta_ticks == 0) {
        return;
    }
    for (auto& inst : instances_) {
        inst.shiftOnLeftTrim(delta_ticks);
    }
}

nlohmann::json EffectStack::toJson() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& inst : instances_) {
        arr.push_back(inst.toJson());
    }
    return arr;
}

EffectStack EffectStack::fromJson(const nlohmann::json& j) {
    EffectStack stack;
    if (!j.is_array()) {
        return stack;
    }
    stack.instances_.reserve(j.size());
    for (const auto& item : j) {
        if (item.is_object()) {
            stack.instances_.push_back(EffectInstance::fromJson(item));
        }
    }
    return stack;
}

} // namespace replaylark::effects
