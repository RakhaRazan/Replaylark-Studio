#include "render/ShaderLibrary.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"

#include <fstream>
#include <sstream>
#include <vector>

namespace replaylark {

void GlShaderProgram::reset() noexcept {
    if (program_id_ != 0) {
        glDeleteProgram(program_id_);
        program_id_ = 0;
    }
    uniform_cache_.clear();
}

void GlShaderProgram::assign(GLuint program_id) noexcept {
    reset();
    program_id_ = program_id;
}

void GlShaderProgram::use() const noexcept {
    if (program_id_ != 0) {
        glUseProgram(program_id_);
    }
}

GLint GlShaderProgram::uniformLocation(const std::string& name) const {
    if (program_id_ == 0) {
        return -1;
    }
    const auto it = uniform_cache_.find(name);
    if (it != uniform_cache_.end()) {
        return it->second;
    }
    const GLint loc = glGetUniformLocation(program_id_, name.c_str());
    uniform_cache_.emplace(name, loc);
    return loc;
}

void GlShaderProgram::setInt(const std::string& name, int value) const {
    const GLint loc = uniformLocation(name);
    if (loc >= 0) {
        glUniform1i(loc, value);
    }
}

void GlShaderProgram::setFloat(const std::string& name, float value) const {
    const GLint loc = uniformLocation(name);
    if (loc >= 0) {
        glUniform1f(loc, value);
    }
}

void ShaderLibrary::initialize(const std::filesystem::path& shaders_dir) {
    shaders_dir_ = shaders_dir;
}

void ShaderLibrary::clear() noexcept {
    programs_.clear();
}

const GlShaderProgram* ShaderLibrary::find(const std::string& name) const noexcept {
    const auto it = programs_.find(name);
    return (it != programs_.end()) ? &it->second : nullptr;
}

Result<std::string> ShaderLibrary::readShaderText(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<std::string>::failure(
            ErrorCode::NotFound,
            "Failed to open shader file: " + PortablePaths::wideToUtf8(path.wstring())
        );
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return Result<std::string>::success(ss.str());
}

Result<GLuint> ShaderLibrary::compileStage(
    GLenum stage,
    const std::string& source,
    const std::string& debug_label
) {
    const GLuint shader = glCreateShader(stage);
    if (shader == 0) {
        return Result<GLuint>::failure(
            ErrorCode::HardwareError,
            "glCreateShader failed for " + debug_label
        );
    }

    const char* src_ptr = source.c_str();
    const GLint src_len = static_cast<GLint>(source.size());
    glShaderSource(shader, 1, &src_ptr, &src_len);
    glCompileShader(shader);

    GLint status = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (status != GL_TRUE) {
        GLint log_len = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_len);
        std::string info_log;
        if (log_len > 1) {
            info_log.resize(static_cast<size_t>(log_len));
            glGetShaderInfoLog(shader, log_len, nullptr, info_log.data());
        }
        glDeleteShader(shader);
        Logger::error("Shader compile error ({}): {}", debug_label, info_log);
        return Result<GLuint>::failure(
            ErrorCode::ParseError,
            "Shader compile failed (" + debug_label + "): " + info_log
        );
    }

    return Result<GLuint>::success(shader);
}

Result<const GlShaderProgram*> ShaderLibrary::getOrLoad(
    const std::string& name,
    const std::string& vert_filename,
    const std::string& frag_filename
) {
    if (const auto* existing = find(name)) {
        return Result<const GlShaderProgram*>::success(existing);
    }

    const std::filesystem::path vert_path = shaders_dir_ / PortablePaths::utf8ToWide(vert_filename);
    const std::filesystem::path frag_path = shaders_dir_ / PortablePaths::utf8ToWide(frag_filename);

    auto vert_src = readShaderText(vert_path);
    if (!vert_src.ok()) {
        return Result<const GlShaderProgram*>::failure(
            vert_src.error().code,
            vert_src.error().message
        );
    }
    auto frag_src = readShaderText(frag_path);
    if (!frag_src.ok()) {
        return Result<const GlShaderProgram*>::failure(
            frag_src.error().code,
            frag_src.error().message
        );
    }

    auto vert_id = compileStage(GL_VERTEX_SHADER, vert_src.value(), vert_filename);
    if (!vert_id.ok()) {
        return Result<const GlShaderProgram*>::failure(
            vert_id.error().code,
            vert_id.error().message
        );
    }

    auto frag_id = compileStage(GL_FRAGMENT_SHADER, frag_src.value(), frag_filename);
    if (!frag_id.ok()) {
        glDeleteShader(vert_id.value());
        return Result<const GlShaderProgram*>::failure(
            frag_id.error().code,
            frag_id.error().message
        );
    }

    const GLuint program = glCreateProgram();
    if (program == 0) {
        glDeleteShader(vert_id.value());
        glDeleteShader(frag_id.value());
        return Result<const GlShaderProgram*>::failure(
            ErrorCode::HardwareError,
            "glCreateProgram failed for " + name
        );
    }

    glAttachShader(program, vert_id.value());
    glAttachShader(program, frag_id.value());
    glLinkProgram(program);

    glDetachShader(program, vert_id.value());
    glDetachShader(program, frag_id.value());
    glDeleteShader(vert_id.value());
    glDeleteShader(frag_id.value());

    GLint link_status = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &link_status);
    if (link_status != GL_TRUE) {
        GLint log_len = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &log_len);
        std::string info_log;
        if (log_len > 1) {
            info_log.resize(static_cast<size_t>(log_len));
            glGetProgramInfoLog(program, log_len, nullptr, info_log.data());
        }
        glDeleteProgram(program);
        Logger::error("Shader link error ({}): {}", name, info_log);
        return Result<const GlShaderProgram*>::failure(
            ErrorCode::ParseError,
            "Shader link failed (" + name + "): " + info_log
        );
    }

    GlShaderProgram wrapped;
    wrapped.assign(program);
    auto [it, _] = programs_.emplace(name, std::move(wrapped));
    Logger::info("ShaderLibrary: compiled and cached '{}'", name);
    return Result<const GlShaderProgram*>::success(&it->second);
}

} // namespace replaylark
