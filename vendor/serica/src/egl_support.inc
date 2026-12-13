// SPDX-License-Identifier: GPL-3.0-or-later
struct EglFailure : std::runtime_error {
    EGLint code;
    EglFailure(const std::string& message, EGLint error) : std::runtime_error(message), code(error) {}
};
struct GlFailure : std::runtime_error {
    GLenum code;
    GlFailure(const std::string& message, GLenum error) : std::runtime_error(message), code(error) {}
};
constexpr GLenum gl_context_lost = 0x0507; // GL_KHR_robustness

[[noreturn]] void egl_error(const char* operation, EGLint error) {
    std::ostringstream message;
    message << operation << " failed (EGL 0x" << std::hex << error << ')';
    if (error == EGL_CONTEXT_LOST) throw PsbGlesContextLost(message.str());
    throw EglFailure(message.str(), error);
}
[[noreturn]] void egl_error(const char* operation) {
    egl_error(operation, eglGetError());
}
void gl_check(const char* operation) {
    const auto error = glGetError();
    if (error == GL_NO_ERROR) return;
    std::ostringstream message;
    message << operation << " failed (GL 0x" << std::hex << error << ')';
    if (error == gl_context_lost) throw PsbGlesContextLost(message.str());
    throw GlFailure(message.str(), error);
}
bool extension(const char* list, std::string_view name) {
    if (!list) return false;
    std::string_view text(list);
    while (!text.empty()) {
        const auto space = text.find(' ');
        if (text.substr(0, space) == name) return true;
        if (space == text.npos) break;
        text.remove_prefix(space + 1);
    }
    return false;
}
struct Binding {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface draw = EGL_NO_SURFACE, read = EGL_NO_SURFACE;
    static Binding current() noexcept {
        return {eglGetCurrentDisplay(), eglGetCurrentContext(),
                eglGetCurrentSurface(EGL_DRAW), eglGetCurrentSurface(EGL_READ)};
    }
};

// GLES and other client APIs can have different current bindings on one thread.
class CurrentScope {
    EGLenum api_;
    Binding caller_, es_;
    EGLDisplay display_;
    EGLint restore_error_ = EGL_SUCCESS;
    bool restored_ = false;
    bool noop_ = false;
public:
    explicit CurrentScope(EGLDisplay display) : api_(eglQueryAPI()),
        caller_(Binding::current()), display_(display) {
        if (api_ != EGL_OPENGL_ES_API) {
            if (!eglBindAPI(EGL_OPENGL_ES_API)) egl_error("eglBindAPI(GLES)");
            es_ = Binding::current();
            if (!eglBindAPI(api_)) egl_error("eglBindAPI(caller)");
        } else es_ = caller_;
    }
    ~CurrentScope() noexcept { if (!restored_) restore(); }
    CurrentScope(const CurrentScope&) = delete;
    CurrentScope& operator=(const CurrentScope&) = delete;
    void bind(EGLSurface surface, EGLContext context) {
        if (api_ == EGL_OPENGL_ES_API && es_.display == display_
            && es_.context == context && es_.draw == surface && es_.read == surface) {
            noop_ = true;
            return;
        }
        noop_ = false;
        if (!eglBindAPI(EGL_OPENGL_ES_API)) egl_error("eglBindAPI(GLES)");
        if (!eglMakeCurrent(display_, surface, surface, context)) egl_error("eglMakeCurrent(renderer)");
    }
    bool restore() noexcept {
        if (noop_) {
            restored_ = true;
            return true;
        }
        const auto record = [this](EGLBoolean result) noexcept {
            if (result == EGL_TRUE) return true;
            const auto error = eglGetError();
            if (restore_error_ == EGL_SUCCESS || error == EGL_CONTEXT_LOST) restore_error_ = error;
            return false;
        };
        bool ok = record(eglBindAPI(EGL_OPENGL_ES_API));
        if (ok) {
            if (es_.context != EGL_NO_CONTEXT)
                ok = record(eglMakeCurrent(es_.display, es_.draw, es_.read, es_.context));
            else {
                const auto current = eglGetCurrentDisplay();
                if (current != EGL_NO_DISPLAY)
                    ok = record(eglMakeCurrent(current, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
            }
        }
        // Binding GLES must not replace the caller's other client API context.
        if (api_ != EGL_OPENGL_ES_API && caller_.context != EGL_NO_CONTEXT) {
            if (!record(eglBindAPI(api_))) ok = false;
            else if (!record(eglMakeCurrent(caller_.display, caller_.draw, caller_.read, caller_.context))) ok = false;
        }
        if (!record(eglBindAPI(api_))) ok = false;
        restored_ = ok;
        return ok;
    }
    void finish() {
        if (!restore()) egl_error("restore caller EGL binding", restore_error_);
    }
    // Only teardown calls this, and only with no caller context in any API.
    void release_empty_thread() noexcept {
        if (!restored_ || caller_.context != EGL_NO_CONTEXT || es_.context != EGL_NO_CONTEXT) return;
        for (EGLenum api : {EGL_OPENGL_API, EGL_OPENVG_API}) {
            if (eglBindAPI(api)) {
                if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
                    eglBindAPI(api_);
                    return;
                }
            } else (void)eglGetError();
        }
        if (!eglReleaseThread()) { eglBindAPI(api_); return; }
        // EGL resets to GLES; retain a non-default caller selection if needed.
        if (api_ != EGL_OPENGL_ES_API) eglBindAPI(api_);
    }
};
struct ShaderRejected : std::runtime_error { using std::runtime_error::runtime_error; };
struct Shader {
    GLuint name = 0;
    ~Shader() noexcept { if (name) glDeleteShader(name); }
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;
    Shader(GLenum kind, std::string_view source) {
        if (source.size() > static_cast<std::size_t>(std::numeric_limits<GLint>::max()))
            throw std::length_error("GL shader source exceeds length range");
        name = glCreateShader(kind);
        if (!name) { gl_check("glCreateShader"); throw std::runtime_error("GL returned shader zero"); }
        // A throwing constructor must explicitly release its own GL handle.
        try {
            const char* bytes = source.data();
            const auto length = static_cast<GLint>(source.size());
            glShaderSource(name, 1, &bytes, &length);
            glCompileShader(name);
            gl_check("compile renderer shader");
            GLint status = GL_FALSE;
            glGetShaderiv(name, GL_COMPILE_STATUS, &status);
            if (!status) {
                std::array<char, 2048> log{};
                glGetShaderInfoLog(name, static_cast<GLsizei>(log.size()), nullptr, log.data());
                throw ShaderRejected(std::string("renderer shader rejected: ") + log.data());
            }
        } catch (...) { glDeleteShader(name); name = 0; throw; }
    }
};
void texture_parameters() {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
