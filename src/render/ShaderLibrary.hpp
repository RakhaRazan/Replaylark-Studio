#pragma once

#include "core/Types.hpp"

#include <glad/glad.h>

#include <filesystem>
#include <string>
#include <unordered_map>

namespace replaylark {

// Deterministic RAII wrapper for OpenGL 3.3 shader programs (Audit Gate A1).
class GlShaderProgram {
public:
    GlShaderProgram() noexcept = default;
    ~GlShaderProgram() noexcept { reset(); }

    GlShaderProgram(const GlShaderProgram&) = delete;
    GlShaderProgram& operator=(const GlShaderProgram&) = delete;

    GlShaderProgram(GlShaderProgram&& other) noexcept
        : program_id_(other.program_id_),
          uniform_cache_(std::move(other.uniform_cache_)) {
        other.program_id_ = 0;
    }

    GlShaderProgram& operator=(GlShaderProgram&& other) noexcept {
        if (this != &other) {
            reset();
            program_id_ = other.program_id_;
            uniform_cache_ = std::move(other.uniform_cache_);
            other.program_id_ = 0;
        }
        return *this;
    }

    void reset() noexcept;
    void assign(GLuint program_id) noexcept;

    GLuint id() const noexcept { return program_id_; }
    bool valid() const noexcept { return program_id_ != 0; }
    void use() const noexcept;

    GLint uniformLocation(const std::string& name) const;
    void setInt(const std::string& name, int value) const;
    void setFloat(const std::string& name, float value) const;

private:
    GLuint program_id_ = 0;
    mutable std::unordered_map<std::string, GLint> uniform_cache_;
};

class ShaderLibrary {
public:
    ShaderLibrary() = default;
    ~ShaderLibrary() noexcept { clear(); }

    ShaderLibrary(const ShaderLibrary&) = delete;
    ShaderLibrary& operator=(const ShaderLibrary&) = delete;

    void initialize(const std::filesystem::path& shaders_dir);

    Result<const GlShaderProgram*> getOrLoad(
        const std::string& name,
        const std::string& vert_filename,
        const std::string& frag_filename
    );

    const GlShaderProgram* find(const std::string& name) const noexcept;
    void clear() noexcept;

private:
    static Result<std::string> readShaderText(const std::filesystem::path& path);
    static Result<GLuint> compileStage(
        GLenum stage,
        const std::string& source,
        const std::string& debug_label
    );

    std::filesystem::path shaders_dir_;
    std::unordered_map<std::string, GlShaderProgram> programs_;
};

} // namespace replaylark
