#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <unordered_map>
#include <vector>

namespace replaylark::effects {

enum class ParamType : int {
    Float = 0,
    Int = 1,
    Bool = 2,
    Enum = 3,
    ColorRGBA = 4,
    Vec2 = 5
};

inline const char* paramTypeToString(ParamType type) noexcept {
    switch (type) {
        case ParamType::Float: return "float";
        case ParamType::Int: return "int";
        case ParamType::Bool: return "bool";
        case ParamType::Enum: return "enum";
        case ParamType::ColorRGBA: return "color_rgba";
        case ParamType::Vec2: return "vec2";
    }
    return "float";
}

struct ParamDesc {
    std::string id;
    std::string label_key;
    std::string unit;
    ParamType type = ParamType::Float;
    nlohmann::json default_val = 0.0;
    double min_val = 0.0;
    double max_val = 1.0;
    double step = 0.01;
    bool animatable = true;
    std::vector<std::string> enum_labels;

    nlohmann::json toJson() const {
        return {
            {"id", id},
            {"labelKey", label_key},
            {"unit", unit},
            {"type", paramTypeToString(type)},
            {"defaultVal", default_val},
            {"minVal", min_val},
            {"maxVal", max_val},
            {"step", step},
            {"animatable", animatable},
            {"enumLabels", enum_labels}
        };
    }
};

struct EffectDescriptor {
    std::string effect_id;
    std::string category; // "color" | "sharpen_blur" | "transform" | "audio"
    std::string label_key;
    std::vector<ParamDesc> params;

    const ParamDesc* findParam(const std::string& param_id) const noexcept {
        for (const auto& p : params) {
            if (p.id == param_id) {
                return &p;
            }
        }
        return nullptr;
    }

    nlohmann::json toJson() const {
        nlohmann::json params_j = nlohmann::json::array();
        for (const auto& p : params) {
            params_j.push_back(p.toJson());
        }
        return {
            {"effectId", effect_id},
            {"category", category},
            {"labelKey", label_key},
            {"params", std::move(params_j)}
        };
    }
};

// Single Source of Truth declarative registry for Phase E3 audio/UI & Phase E4 shaders.
class EffectRegistry {
public:
    static const EffectRegistry& instance() {
        static const EffectRegistry kRegistry = createDefault();
        return kRegistry;
    }

    const std::vector<EffectDescriptor>& descriptors() const noexcept {
        return descriptors_;
    }

    const EffectDescriptor* find(const std::string& effect_id) const noexcept {
        const auto it = index_by_id_.find(effect_id);
        if (it == index_by_id_.end()) {
            return nullptr;
        }
        return &descriptors_[it->second];
    }

    nlohmann::json toJson() const {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& d : descriptors_) {
            arr.push_back(d.toJson());
        }
        return arr;
    }

private:
    void registerDescriptor(EffectDescriptor desc) {
        const size_t idx = descriptors_.size();
        index_by_id_[desc.effect_id] = idx;
        descriptors_.push_back(std::move(desc));
    }

    static EffectRegistry createDefault() {
        EffectRegistry reg;

        // 1. Single-pass Uber Color Grade
        reg.registerDescriptor(EffectDescriptor{
            "color_grade_uber",
            "color",
            "effects_e3.fx_color_grade",
            {
                {"exposure", "effects_e3.param_exposure", "EV", ParamType::Float, 0.0, -2.0, 2.0, 0.05, true, {}},
                {"brightness", "effects_e3.param_brightness", "", ParamType::Float, 0.0, -0.5, 0.5, 0.01, true, {}},
                {"contrast", "effects_e3.param_contrast", "", ParamType::Float, 1.0, 0.5, 2.0, 0.02, true, {}},
                {"saturation", "effects_e3.param_saturation", "", ParamType::Float, 1.0, 0.0, 2.0, 0.02, true, {}},
                {"gamma", "effects_e3.param_gamma", "", ParamType::Float, 1.0, 0.5, 2.0, 0.02, true, {}},
                {"temperature", "effects_e3.param_temperature", "", ParamType::Float, 0.0, -1.0, 1.0, 0.02, true, {}},
                {"tint", "effects_e3.param_tint", "", ParamType::Float, 0.0, -1.0, 1.0, 0.02, true, {}}
            }
        });

        // 2. 9-tap AMD-style CAS Sharpen
        reg.registerDescriptor(EffectDescriptor{
            "cas_sharpen",
            "sharpen_blur",
            "effects_e3.fx_cas_sharpen",
            {
                {"strength", "effects_e3.param_strength", "", ParamType::Float, 0.35, 0.0, 1.0, 0.02, true, {}}
            }
        });

        // 3. 2-pass Separable Gaussian Blur
        reg.registerDescriptor(EffectDescriptor{
            "gaussian_blur",
            "sharpen_blur",
            "effects_e3.fx_gaussian_blur",
            {
                {"radius", "effects_e3.param_radius", "px", ParamType::Float, 4.0, 0.0, 25.0, 0.5, true, {}}
            }
        });

        // 4. 2D Affine Transform & Crop
        reg.registerDescriptor(EffectDescriptor{
            "transform_2d",
            "transform",
            "effects_e3.fx_transform_2d",
            {
                {"pos_x", "effects_e3.param_pos_x", "px", ParamType::Float, 0.0, -1920.0, 1920.0, 1.0, true, {}},
                {"pos_y", "effects_e3.param_pos_y", "px", ParamType::Float, 0.0, -1080.0, 1080.0, 1.0, true, {}},
                {"scale_x", "effects_e3.param_scale_x", "x", ParamType::Float, 1.0, 0.1, 4.0, 0.02, true, {}},
                {"scale_y", "effects_e3.param_scale_y", "x", ParamType::Float, 1.0, 0.1, 4.0, 0.02, true, {}},
                {"rotation_deg", "effects_e3.param_rotation", "deg", ParamType::Float, 0.0, -180.0, 180.0, 0.5, true, {}},
                {"crop_l", "effects_e3.param_crop_l", "%", ParamType::Float, 0.0, 0.0, 0.49, 0.005, true, {}},
                {"crop_t", "effects_e3.param_crop_t", "%", ParamType::Float, 0.0, 0.0, 0.49, 0.005, true, {}},
                {"crop_r", "effects_e3.param_crop_r", "%", ParamType::Float, 0.0, 0.0, 0.49, 0.005, true, {}},
                {"crop_b", "effects_e3.param_crop_b", "%", ParamType::Float, 0.0, 0.0, 0.49, 0.005, true, {}},
                {"opacity", "effects_e3.param_opacity", "", ParamType::Float, 1.0, 0.0, 1.0, 0.02, true, {}},
                {"aspect_mode", "effects_e3.param_aspect_mode", "", ParamType::Enum, 0, 0.0, 3.0, 1.0, false, {"fit", "fill", "crop", "stretch"}}
            }
        });

        // 5. Audio Gain & Tone
        reg.registerDescriptor(EffectDescriptor{
            "audio_gain_tone",
            "audio",
            "effects_e3.fx_audio_gain_tone",
            {
                {"gain_db", "effects_e3.param_gain_db", "dB", ParamType::Float, 0.0, -24.0, 12.0, 0.5, true, {}},
                {"pan", "effects_e3.param_pan", "", ParamType::Float, 0.0, -1.0, 1.0, 0.05, true, {}},
                {"low_shelf_db", "effects_e3.param_low_shelf", "dB", ParamType::Float, 0.0, -12.0, 12.0, 0.5, true, {}},
                {"high_shelf_db", "effects_e3.param_high_shelf", "dB", ParamType::Float, 0.0, -12.0, 12.0, 0.5, true, {}}
            }
        });

        return reg;
    }

    std::vector<EffectDescriptor> descriptors_;
    std::unordered_map<std::string, size_t> index_by_id_;
};

} // namespace replaylark::effects
