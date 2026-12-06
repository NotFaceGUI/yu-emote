// SPDX-License-Identifier: GPL-3.0-or-later
// Serica desktop player for quickly validating YU-RIS E-mote timelines.
// This harness links Serica, so it is GPL-3.0-or-later and lives outside the
// MIT/Apache-2.0 yu-emote tree.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include <serica/gles.hpp>
#include <serica/motion.hpp>
#include <serica/psb_gpu_frame.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' \
version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr int kCmdTimelines = 1001;
constexpr int kCmdPlay = 1002;
constexpr int kCmdRestart = 1003;
constexpr int kCmdStop = 1004;
constexpr int kCmdLoop = 1005;
constexpr int kCmdVariables = 1006;
constexpr int kCmdVarSlider = 1007;
constexpr int kCmdFit = 1010;
constexpr int kCmdOpen = 1011;
constexpr int kCmdModel = 1012;
constexpr int kCmdPresetFirst = 1101;
constexpr int kCmdQuit = 1200;
constexpr UINT_PTR kTimerId = 1;

constexpr COLORREF kWindowBg = RGB(246, 246, 249);
constexpr COLORREF kPanelBg = RGB(232, 233, 238);
constexpr COLORREF kBorderColor = RGB(180, 182, 190);

std::wstring utf8_to_wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(std::size_t(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size);
    return out;
}

std::string wide_to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(std::size_t(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::vector<std::uint8_t> read_file_wide(const std::wstring& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open PSB file");
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty()) in.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!in) throw std::runtime_error("cannot read PSB file");
    return bytes;
}

struct TimelineMeta {
    std::string label;
    double length = 0;
    bool loop = false;
};

struct Shared {
    std::mutex mutex;
    std::shared_ptr<const std::vector<std::uint8_t>> pixels;
    unsigned width = 0, height = 0;
    std::uint64_t version = 0;
    std::wstring status;
    bool paused = true;
};

struct Command {
    enum class Kind { play, stop, set_variable, set_paused, set_loop, set_fit, restart, resize };
    Kind kind;
    std::string name;
    float value = 0;
    bool flag = false;
    unsigned width = 0;
    unsigned height = 0;
};

class Engine {
public:
    Engine(std::shared_ptr<serica::PsbModel> model, HWND view_window, unsigned width, unsigned height,
           std::vector<TimelineMeta> timelines, Shared* shared, bool gpu, bool fit)
        : model_(std::move(model)), view_window_(view_window), width_(width), height_(height),
          native_width_(width), native_height_(height), timelines_(std::move(timelines)),
          shared_(shared), gpu_requested_(gpu), fit_(fit), rgba_(std::size_t(width) * height * 4) {
        for (const auto& meta : timelines_) lengths_[meta.label] = meta;
    }

    ~Engine() { stop(); }

    void start() {
        if (!wake_) wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        running_ = true;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        running_ = false;
        if (wake_) SetEvent(wake_);
        if (thread_.joinable()) thread_.join();
        if (wake_) {
            CloseHandle(wake_);
            wake_ = nullptr;
        }
    }

    void post(Command command) {
        {
            std::lock_guard<std::mutex> lock(commands_mutex_);
            commands_.push_back(std::move(command));
        }
        if (wake_) SetEvent(wake_);
    }

    bool paused() const { return paused_.load(); }

private:
    void init_egl() {
        egl_display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (egl_display_ == EGL_NO_DISPLAY) throw std::runtime_error("eglGetDisplay failed");
        EGLint major = 0, minor = 0;
        if (!eglInitialize(egl_display_, &major, &minor)) {
            egl_display_ = EGL_NO_DISPLAY;
            throw std::runtime_error("eglInitialize failed");
        }
        egl_initialized_ = true;
        const EGLint config_attribs[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_NONE};
        EGLConfig config{};
        EGLint count = 0;
        if (!eglChooseConfig(egl_display_, config_attribs, &config, 1, &count) || count < 1)
            throw std::runtime_error("eglChooseConfig failed");
        if (!view_window_) throw std::runtime_error("no GL view window");
        egl_surface_ = eglCreateWindowSurface(egl_display_, config,
                                              reinterpret_cast<EGLNativeWindowType>(view_window_), nullptr);
        if (egl_surface_ == EGL_NO_SURFACE) throw std::runtime_error("eglCreateWindowSurface failed");
        eglSwapInterval(egl_display_, 1);
        const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        egl_context_ = eglCreateContext(egl_display_, config, EGL_NO_CONTEXT, context_attribs);
        if (egl_context_ == EGL_NO_CONTEXT) throw std::runtime_error("eglCreateContext failed");
        if (!eglMakeCurrent(egl_display_, egl_surface_, egl_surface_, egl_context_))
            throw std::runtime_error("eglMakeCurrent failed");
        RECT client{};
        GetClientRect(view_window_, &client);
        viewport_width_ = std::max(1L, client.right);
        viewport_height_ = std::max(1L, client.bottom);
    }

    void shutdown_egl() noexcept {
        if (egl_display_ != EGL_NO_DISPLAY) {
            eglMakeCurrent(egl_display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (egl_context_ != EGL_NO_CONTEXT) eglDestroyContext(egl_display_, egl_context_);
            if (egl_surface_ != EGL_NO_SURFACE) eglDestroySurface(egl_display_, egl_surface_);
            if (egl_initialized_) eglTerminate(egl_display_);
            eglReleaseThread();
        }
        egl_display_ = EGL_NO_DISPLAY;
        egl_surface_ = EGL_NO_SURFACE;
        egl_context_ = EGL_NO_CONTEXT;
        egl_initialized_ = false;
    }

    void shutdown_backend() noexcept {
        producer_.reset();
        renderer_.reset();
        shutdown_egl();
    }

    void apply_view_fit(bool enabled) {
        fit_ = enabled;
        if (!player_) return;
        if (!enabled) {
            player_->setScale(1.0f, 0, 0);
            player_->setCoord(0, 0, 0, 0);
            player_->progress(0);
            dirty_ = true;
            return;
        }
        try {
            serica::psb::Pose pose;
            for (std::uint32_t i = 0; i < player_->countVariables(); ++i) {
                if (const auto name = player_->getVariableLabelAt(i))
                    pose.variables[*name] = player_->getVariable(name->c_str());
            }
            pose.scale = 1;
            pose.x = pose.y = 0;
            const auto plan = serica::psb::prepare_gpu_frame(model_, pose, viewport_width_, viewport_height_);
            double min_x = 1e9, min_y = 1e9, max_x = -1e9, max_y = -1e9;
            for (const auto& mesh : plan.meshes) {
                for (const auto& vertex : mesh.vertices) {
                    const double x = vertex.x - viewport_width_ * 0.5 + model_->screen.origin_x;
                    const double y = vertex.y - viewport_height_ * 0.5 + model_->screen.origin_y;
                    min_x = std::min(min_x, x); max_x = std::max(max_x, x);
                    min_y = std::min(min_y, y); max_y = std::max(max_y, y);
                }
            }
            if (!(max_x > min_x && max_y > min_y)) return;
            constexpr double margin = 24;
            const double center_x = (min_x + max_x) * 0.5;
            const double center_y = (min_y + max_y) * 0.5;
            double scale = std::min((viewport_width_ - 2 * margin) / (max_x - min_x),
                                    (viewport_height_ - 2 * margin) / (max_y - min_y));
            // Draw at native resolution when the viewport is large enough;
            // never upscale the model above 1:1.
            scale = std::clamp(scale, 0.05, 1.0);
            player_->setScale(float(scale), 0, 0);
            player_->setCoord(float(model_->screen.origin_x - scale * center_x),
                              float(model_->screen.origin_y - scale * center_y), 0, 0);
            player_->progress(0);
            fit_scale_ = scale;
            dirty_ = true;
        } catch (...) {
            player_->setScale(1.0f, 0, 0);
            player_->setCoord(0, 0, 0, 0);
            player_->progress(0);
            dirty_ = true;
        }
    }

    void init_backend() {
        RECT client{};
        GetClientRect(view_window_, &client);
        viewport_width_ = std::max(1L, client.right);
        viewport_height_ = std::max(1L, client.bottom);
        if (!gpu_requested_) {
            // CPU fallback: render through Serica's compositor and let the
            // parent window blit the RGBA rows. The GL child stays hidden.
            ShowWindow(view_window_, SW_HIDE);
            width_ = viewport_width_;
            height_ = viewport_height_;
            rgba_.assign(std::size_t(width_) * height_ * 4, 0);
            producer_ = serica::make_psb_surface_producer(
                model_, [] { return std::uint32_t{0}; });
            producer_->set_framebuffer_size(width_, height_);
            player_ = producer_->player();
            if (!player_) throw std::runtime_error("no E-mote player");
            player_->show();
            apply_view_fit(fit_);
            backend_ = "CPU compositor";
            return;
        }
        init_egl();
        renderer_ = serica::make_psb_gles_renderer(egl_display_, egl_surface_, egl_context_, {});
        producer_ = serica::make_psb_surface_producer(
            model_, [] { return std::uint32_t{0}; }, renderer_);
        producer_->set_framebuffer_size(viewport_width_, viewport_height_);
        player_ = producer_->player();
        if (!player_) throw std::runtime_error("no E-mote player");
        player_->show();
        apply_view_fit(fit_);
        const auto* renderer_name = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        backend_ = renderer_name && std::strstr(renderer_name, "ANGLE")
                       ? std::string("GPU direct (ANGLE/D3D11)")
                       : std::string("GPU direct") + (renderer_name ? std::string(": ") + renderer_name : "");
    }

    void run() {
        try {
            init_backend();
        } catch (const std::exception& error) {
            error_ = error.what();
            paused_ = true;
            publish_status_only();
            while (running_) WaitForSingleObject(wake_, 100);
            shutdown_backend();
            return;
        }

        auto last = std::chrono::steady_clock::now();
        auto fps_start = last;
        int fps_frames = 0;
        auto next = last;

        while (running_) {
            apply_commands();

            auto now = std::chrono::steady_clock::now();
            const bool playing = !paused_ && !timeline_.empty();
            if (playing) {
                double dt = std::chrono::duration<double>(now - last).count();
                if (dt < 0) dt = 0;
                if (dt > 0.25) dt = 0.25;
                last = now;
                if (dt > 0) {
                    advance(dt * 60.0);
                    dirty_ = true;
                }
            } else {
                last = now;
            }

            if (dirty_) {
                try {
                    render();
                    error_.clear();
                } catch (const std::exception& error) {
                    error_ = error.what();
                    paused_ = true;
                    publish_status_only();
                }
                dirty_ = false;
                ++fps_frames;
            }

            now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - fps_start).count();
            if (elapsed >= 0.5) {
                fps_ = fps_frames / elapsed;
                fps_frames = 0;
                fps_start = now;
                if (playing) publish_status_only();
            }

            DWORD wait = 100;
            if (playing) {
                next += std::chrono::milliseconds(16);
                const auto now2 = std::chrono::steady_clock::now();
                if (next < now2) next = now2;
                wait = DWORD(std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                        next - now2).count()));
            }
            if (running_) WaitForSingleObject(wake_, wait);
        }
        shutdown_backend();
    }

    void apply_commands() {
        std::vector<Command> local;
        {
            std::lock_guard<std::mutex> lock(commands_mutex_);
            local.swap(commands_);
        }
        for (const auto& command : local) {
            try {
                switch (command.kind) {
                case Command::Kind::play:
                    player_->show();
                    player_->playTimeline(command.name.c_str(), 0);
                    timeline_ = command.name;
                    tick_ = 0;
                    paused_ = false;
                    dirty_ = true;
                    break;
                case Command::Kind::stop:
                    player_->stopTimeline("");
                    timeline_.clear();
                    tick_ = 0;
                    paused_ = true;
                    dirty_ = true;
                    break;
                case Command::Kind::restart:
                    if (!timeline_.empty()) {
                        player_->playTimeline(timeline_.c_str(), 0);
                        tick_ = 0;
                        paused_ = false;
                        dirty_ = true;
                    }
                    break;
                case Command::Kind::set_variable:
                    player_->setVariable(command.name.c_str(), command.value, 0, 0);
                    dirty_ = true;
                    break;
                case Command::Kind::set_paused:
                    paused_ = command.flag;
                    dirty_ = true;
                    break;
                case Command::Kind::set_loop:
                    loop_ = command.flag;
                    break;
                case Command::Kind::set_fit:
                    apply_view_fit(command.flag);
                    break;
                case Command::Kind::resize:
                    if (command.width && command.height) {
                        viewport_width_ = command.width;
                        viewport_height_ = command.height;
                        if (!gpu_requested_) {
                            width_ = viewport_width_;
                            height_ = viewport_height_;
                            rgba_.assign(std::size_t(width_) * height_ * 4, 0);
                            if (producer_) producer_->set_framebuffer_size(width_, height_);
                        }
                        if (fit_) apply_view_fit(true);
                        else dirty_ = true;
                    }
                    break;
                }
            } catch (const std::exception& error) {
                error_ = error.what();
                paused_ = true;
                dirty_ = true;
            }
        }
        if (!local.empty()) publish_status_only();
    }

    void advance(double frames) {
        frames = std::min(frames, 4.0);
        while (frames > 1e-6) {
            const double step = std::min(frames, 1.0);
            player_->progress(float(step));
            tick_ += step;
            frames -= step;
        }
        if (!timeline_.empty() && !player_->isTimelinePlaying(timeline_.c_str())) {
            if (loop_) {
                player_->playTimeline(timeline_.c_str(), 0);
                tick_ = 0;
            } else {
                paused_ = true;
            }
        }
    }

    void render() {
        if (viewport_width_ == 0 || viewport_height_ == 0) return;
        const auto begin = std::chrono::steady_clock::now();
        if (!gpu_requested_) {
            if (rgba_.size() != std::size_t(width_) * height_ * 4)
                rgba_.assign(std::size_t(width_) * height_ * 4, 0);
            serica::MutableRgbaPixels dst{rgba_.data(), rgba_.size(),
                                          std::size_t(width_) * 4, width_, height_};
            producer_->render_surface(dst);
            auto buffer = acquire_buffer();
            composite(*buffer);
            {
                std::lock_guard<std::mutex> lock(shared_->mutex);
                shared_->pixels = std::move(buffer);
                shared_->width = width_;
                shared_->height = height_;
                ++shared_->version;
                shared_->paused = paused_;
            }
            render_ms_ = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - begin).count();
            InvalidateRect(GetParent(view_window_), nullptr, FALSE);
            publish_status_only();
            return;
        }
        glViewport(0, 0, GLsizei(viewport_width_), GLsizei(viewport_height_));
        glClearColor(0.955f, 0.957f, 0.965f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        player_->render();
        if (renderer_) {
            const auto stats = renderer_->stats();
            gpu_prepare_ms_ = stats.last_prepare_ms;
            gpu_draw_ms_ = stats.last_draw_ms;
            gpu_read_ms_ = 0;
        }
        const auto before_swap = std::chrono::steady_clock::now();
        render_ms_ = std::chrono::duration<double, std::milli>(before_swap - begin).count();
        if (!eglSwapBuffers(egl_display_, egl_surface_))
            throw std::runtime_error("eglSwapBuffers failed");
        swap_ms_ = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - before_swap).count();
        publish_status_only();
    }

    std::shared_ptr<std::vector<std::uint8_t>> acquire_buffer() {
        for (auto& buffer : buffers_) {
            if (buffer.use_count() == 1) return buffer;
        }
        buffers_.push_back(std::make_shared<std::vector<std::uint8_t>>(std::size_t(width_) * height_ * 4));
        return buffers_.back();
    }

    void composite(std::vector<std::uint8_t>& out) const {
        static constexpr unsigned cell = 20;
        for (unsigned y = 0; y < height_; ++y) {
            for (unsigned x = 0; x < width_; ++x) {
                const auto* src = &rgba_[(std::size_t(y) * width_ + x) * 4];
                auto* dst = &out[(std::size_t(y) * width_ + x) * 4];
                const bool light = ((x / cell) + (y / cell)) & 1;
                const unsigned bg_r = light ? 255 : 236;
                const unsigned bg_g = light ? 255 : 238;
                const unsigned bg_b = light ? 255 : 243;
                const unsigned alpha = src[3];
                const unsigned inverse = 255 - alpha;
                dst[0] = std::uint8_t((src[2] * alpha + bg_b * inverse + 127) / 255);
                dst[1] = std::uint8_t((src[1] * alpha + bg_g * inverse + 127) / 255);
                dst[2] = std::uint8_t((src[0] * alpha + bg_r * inverse + 127) / 255);
                dst[3] = 255;
            }
        }
    }

    std::wstring status_line() const {
        wchar_t buffer[512];
        const std::wstring backend = utf8_to_wide(backend_);
        if (!timeline_.empty()) {
            const auto found = lengths_.find(timeline_);
            const double length = found == lengths_.end() ? 0.0 : found->second.length;
            const bool loop = found != lengths_.end() && found->second.loop;
            const double shown = loop && length > 0 ? std::fmod(tick_, length) : tick_;
            const std::wstring label = utf8_to_wide(timeline_);
            wchar_t timing[128]{};
            if (backend_.rfind("GPU", 0) == 0)
                swprintf_s(timing, L"   p%.1f d%.1f s%.1f", gpu_prepare_ms_, gpu_draw_ms_, swap_ms_);
            swprintf_s(buffer, L"%s | %s   %5.1f / %.0f   %s   %.0f fps   %.1f ms%s%s",
                       backend.c_str(), label.c_str(), shown, length,
                       paused_ ? L"paused" : L"playing", fps_, render_ms_,
                       loop ? L"   [loop]" : L"", timing);
        } else {
            swprintf_s(buffer, L"%s | No timeline - select one on the left   %.0f fps   %.1f ms",
                       backend.c_str(), fps_, render_ms_);
        }
        if (!error_.empty()) {
            std::wstring text = buffer;
            text += L"   ERROR: ";
            text += utf8_to_wide(error_);
            return text;
        }
        return buffer;
    }

    void publish_status_only() {
        std::lock_guard<std::mutex> lock(shared_->mutex);
        shared_->paused = paused_;
        shared_->status = status_line();
    }

    std::shared_ptr<serica::PsbModel> model_;
    HWND view_window_ = nullptr;
    std::unique_ptr<serica::EmoteSurfaceProducer> producer_;
    std::shared_ptr<serica::PsbFrameRenderer> renderer_;
    serica::EmotePlayer* player_ = nullptr;
    bool gpu_requested_ = false;
    bool fit_ = true;
    double fit_scale_ = 1.0;
    std::string backend_;
    bool egl_initialized_ = false;
    EGLDisplay egl_display_ = EGL_NO_DISPLAY;
    EGLSurface egl_surface_ = EGL_NO_SURFACE;
    EGLContext egl_context_ = EGL_NO_CONTEXT;
    unsigned width_ = 0, height_ = 0;
    unsigned native_width_ = 0, native_height_ = 0;
    unsigned viewport_width_ = 800, viewport_height_ = 1080;
    std::vector<TimelineMeta> timelines_;
    std::map<std::string, TimelineMeta> lengths_;
    Shared* shared_ = nullptr;

    std::vector<std::uint8_t> rgba_;
    std::vector<std::shared_ptr<std::vector<std::uint8_t>>> buffers_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{true};
    bool loop_ = true;
    bool dirty_ = true;
    std::string timeline_;
    double tick_ = 0;
    double fps_ = 0;
    double render_ms_ = 0;
    double gpu_prepare_ms_ = 0;
    double gpu_draw_ms_ = 0;
    double gpu_read_ms_ = 0;
    double composite_ms_ = 0;
    double swap_ms_ = 0;
    std::string error_;
    HANDLE wake_ = nullptr;
    std::mutex commands_mutex_;
    std::vector<Command> commands_;
};

struct App {
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    HWND view_window = nullptr;
    HWND timeline_list = nullptr;
    HWND play_button = nullptr;
    HWND restart_button = nullptr;
    HWND stop_button = nullptr;
    HWND loop_check = nullptr;
    HWND fit_check = nullptr;
    HWND open_button = nullptr;
    HWND model_label = nullptr;
    HWND model_combo = nullptr;
    HWND status = nullptr;
    HWND variable_list = nullptr;
    HWND variable_slider = nullptr;
    HWND variable_value = nullptr;
    HWND hint = nullptr;
    HWND labels[2]{};
    HWND presets[6]{};

    HFONT font = nullptr;
    HFONT bold_font = nullptr;
    HBRUSH background = nullptr;
    HBRUSH panel = nullptr;
    HBRUSH border = nullptr;
    HDC memory_dc = nullptr;
    HBITMAP memory_bitmap = nullptr;
    HBITMAP memory_old_bitmap = nullptr;
    int memory_width = 0;
    int memory_height = 0;
    std::wstring last_status;
    std::wstring last_play_label;

    std::unique_ptr<Engine> engine;
    Shared shared;
    std::vector<TimelineMeta> timelines;
    std::vector<std::string> variables;
    std::map<std::string, float> values;

    int current_timeline = -1;
    int current_variable = -1;
    std::uint64_t last_version = 0;
    unsigned last_frame_width = 0;
    unsigned last_frame_height = 0;
    int timer_ticks = 0;
    float zoom = 1.0f;

    std::wstring current_psb;
    std::vector<std::wstring> psb_paths;
    int current_model = -1;
    bool suppress_model_change = false;
    std::optional<std::uint32_t> seed;
    bool gpu = true;
    bool fit = true;
    unsigned canvas_width = 0;
    unsigned canvas_height = 0;

    RECT client{};
    RECT clip{};
    RECT view{};
};

App g_app;

bool load_psb(const std::wstring& path, std::wstring& error);

const wchar_t* kPresetNames[6] = {L"Neutral", L"Smile", L"Blink", L"Tears", L"Angry", L"Wink"};

void set_font(HWND control, HFONT font) { SendMessageW(control, WM_SETFONT, WPARAM(font), TRUE); }

void apply_preset(int index) {
    struct Value { const char* name; float value; };
    static const std::map<int, std::vector<Value>> presets{
        {0, {{"face_mouth", 0}, {"face_eyebrow", 0}, {"face_eye_open", 0}, {"face_cheek", 0},
             {"face_tears", 0}, {"face_talk", 0}, {"head_LR", 0}, {"head_UD", 0},
             {"body_LR", 0}, {"body_UD", 0}, {"all_LR", 0}, {"all_UD", 0}}},
        {1, {{"face_mouth", 35}, {"face_eyebrow", 45}, {"face_eye_open", 0}, {"face_cheek", 35}}},
        {2, {{"face_eye_open", -100}}},
        {3, {{"face_tears", 100}, {"face_cheek", 85}}},
        {4, {{"face_eyebrow", -65}, {"face_mouth", -35}}},
        {5, {{"face_eye_open", -65}, {"face_mouth", 25}}},
    };
    const auto found = presets.find(index);
    if (found == presets.end() || !g_app.engine) return;
    for (const auto& entry : found->second) {
        const std::string name = entry.name;
        if (std::find(g_app.variables.begin(), g_app.variables.end(), name) == g_app.variables.end()) continue;
        g_app.values[name] = entry.value;
        g_app.engine->post({Command::Kind::set_variable, name, entry.value});
    }
    if (g_app.current_variable >= 0) {
        const auto& name = g_app.variables[g_app.current_variable];
        const auto value = g_app.values[name];
        SendMessageW(g_app.variable_slider, TBM_SETPOS, TRUE, LPARAM(std::lround(value)));
        wchar_t text[128];
        swprintf_s(text, L"%hs = %.0f", name.c_str(), value);
        SetWindowTextW(g_app.variable_value, text);
    }
}

void recalc_view() {
    const int width = g_app.last_frame_width ? int(g_app.last_frame_width) : 800;
    const int height = g_app.last_frame_height ? int(g_app.last_frame_height) : 1080;
    const int available_width = g_app.clip.right - g_app.clip.left;
    const int available_height = g_app.clip.bottom - g_app.clip.top;
    if (available_width <= 0 || available_height <= 0) return;
    const float fit = std::min(float(available_width) / width, float(available_height) / height) * g_app.zoom;
    const int view_width = std::max(1, int(std::lround(width * fit)));
    const int view_height = std::max(1, int(std::lround(height * fit)));
    g_app.view.left = g_app.clip.left + (available_width - view_width) / 2;
    g_app.view.top = g_app.clip.top + (available_height - view_height) / 2;
    g_app.view.right = g_app.view.left + view_width;
    g_app.view.bottom = g_app.view.top + view_height;
}

void layout(HWND window) {
    GetClientRect(window, &g_app.client);
    const int width = g_app.client.right;
    const int height = g_app.client.bottom;
    const int left_width = 250;
    const int right_width = 300;
    const int right_x = width - right_width - 12;

    MoveWindow(g_app.play_button, 12, 10, 84, 28, TRUE);
    MoveWindow(g_app.restart_button, 102, 10, 84, 28, TRUE);
    MoveWindow(g_app.stop_button, 192, 10, 70, 28, TRUE);
    MoveWindow(g_app.loop_check, 274, 13, 80, 22, TRUE);
    MoveWindow(g_app.fit_check, 358, 13, 60, 22, TRUE);
    MoveWindow(g_app.open_button, 426, 10, 82, 28, TRUE);
    MoveWindow(g_app.status, 518, 14, std::max(100, width - 532), 22, TRUE);

    MoveWindow(g_app.model_label, 12, 52, left_width, 20, TRUE);
    MoveWindow(g_app.model_combo, 12, 72, left_width, 260, TRUE);
    MoveWindow(g_app.labels[0], 12, 106, left_width, 20, TRUE);
    MoveWindow(g_app.timeline_list, 12, 128, left_width, std::max(80, height - 222), TRUE);
    MoveWindow(g_app.hint, 12, std::max(80, height - 84), left_width, 64, TRUE);

    MoveWindow(g_app.labels[1], right_x, 54, right_width, 20, TRUE);
    MoveWindow(g_app.variable_list, right_x, 76, right_width, 230, TRUE);
    MoveWindow(g_app.variable_slider, right_x, 314, right_width, 32, TRUE);
    MoveWindow(g_app.variable_value, right_x + 2, 348, right_width - 4, 22, TRUE);
    for (int i = 0; i < 6; ++i) {
        const int column = i % 2;
        const int row = i / 2;
        MoveWindow(g_app.presets[i], right_x + column * (right_width / 2), 384 + row * 34,
                   right_width / 2 - 4, 28, TRUE);
    }

    g_app.clip.left = 12 + left_width + 12;
    g_app.clip.top = 76;
    g_app.clip.right = right_x - 12;
    g_app.clip.bottom = height - 12;
    if (g_app.view_window) {
        MoveWindow(g_app.view_window, g_app.clip.left, g_app.clip.top,
                   std::max(1L, g_app.clip.right - g_app.clip.left),
                   std::max(1L, g_app.clip.bottom - g_app.clip.top), TRUE);
        if (g_app.engine) {
            Command resize{Command::Kind::resize};
            resize.width = unsigned(std::max(1L, g_app.clip.right - g_app.clip.left));
            resize.height = unsigned(std::max(1L, g_app.clip.bottom - g_app.clip.top));
            g_app.engine->post(resize);
        }
    }
    recalc_view();

    InvalidateRect(window, nullptr, TRUE);
}

void update_status() {
    std::wstring status;
    {
        std::lock_guard<std::mutex> lock(g_app.shared.mutex);
        status = g_app.shared.status;
    }
    if (!status.empty() && status != g_app.last_status) {
        g_app.last_status = status;
        SetWindowTextW(g_app.status, status.c_str());
    }
}

void ensure_memory_dc(HDC window_dc, int width, int height) {
    if (!g_app.memory_dc) g_app.memory_dc = CreateCompatibleDC(window_dc);
    if (width == g_app.memory_width && height == g_app.memory_height) return;
    if (g_app.memory_bitmap) {
        SelectObject(g_app.memory_dc, g_app.memory_old_bitmap);
        DeleteObject(g_app.memory_bitmap);
        g_app.memory_bitmap = nullptr;
    }
    g_app.memory_bitmap = CreateCompatibleBitmap(window_dc, std::max(1, width), std::max(1, height));
    g_app.memory_old_bitmap = HBITMAP(SelectObject(g_app.memory_dc, g_app.memory_bitmap));
    g_app.memory_width = width;
    g_app.memory_height = height;
}

void paint(HWND window) {
    PAINTSTRUCT paint_struct{};
    HDC window_dc = BeginPaint(window, &paint_struct);
    GetClientRect(window, &g_app.client);
    const int client_width = g_app.client.right;
    const int client_height = g_app.client.bottom;
    ensure_memory_dc(window_dc, client_width, client_height);
    HDC dc = g_app.memory_dc;

    FillRect(dc, &g_app.client, g_app.background);
    RECT left{4, 48, 262, client_height - 4};
    RECT right{client_width - 312, 48, client_width - 4, client_height - 4};
    FillRect(dc, &left, g_app.panel);
    FillRect(dc, &right, g_app.panel);
    RECT center{g_app.clip.left - 4, g_app.clip.top - 4, g_app.clip.right + 4, g_app.clip.bottom + 4};
    FillRect(dc, &center, g_app.panel);

    std::shared_ptr<const std::vector<std::uint8_t>> pixels;
    unsigned width = 0, height = 0;
    {
        std::lock_guard<std::mutex> lock(g_app.shared.mutex);
        pixels = g_app.shared.pixels;
        width = g_app.shared.width;
        height = g_app.shared.height;
    }

    if (pixels && width && height && !g_app.view.right) recalc_view();

    if (pixels && width && height) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = LONG(width);
        info.bmiHeader.biHeight = -LONG(height);
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;

        const int saved = SaveDC(dc);
        IntersectClipRect(dc, g_app.clip.left, g_app.clip.top, g_app.clip.right, g_app.clip.bottom);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, g_app.view.left, g_app.view.top,
                      g_app.view.right - g_app.view.left, g_app.view.bottom - g_app.view.top,
                      0, 0, int(width), int(height), pixels->data(), &info, DIB_RGB_COLORS, SRCCOPY);
        RestoreDC(dc, saved);
    }

    FrameRect(dc, &g_app.view, g_app.border);
    BitBlt(window_dc, 0, 0, client_width, client_height, dc, 0, 0, SRCCOPY);
    EndPaint(window, &paint_struct);
}

void select_variable(int selection) {
    if (selection < 0 || selection >= int(g_app.variables.size())) return;
    g_app.current_variable = selection;
    const auto& name = g_app.variables[selection];
    const float value = g_app.values[name];
    SendMessageW(g_app.variable_slider, TBM_SETPOS, TRUE, LPARAM(std::lround(value)));
    wchar_t text[128];
    swprintf_s(text, L"%hs = %.0f", name.c_str(), value);
    SetWindowTextW(g_app.variable_value, text);
}

void on_timer() {
    std::uint64_t version = 0;
    bool paused = true;
    unsigned frame_width = 0, frame_height = 0;
    {
        std::lock_guard<std::mutex> lock(g_app.shared.mutex);
        version = g_app.shared.version;
        paused = g_app.shared.paused;
        frame_width = g_app.shared.width;
        frame_height = g_app.shared.height;
    }
    if (frame_width != g_app.last_frame_width || frame_height != g_app.last_frame_height) {
        g_app.last_frame_width = frame_width;
        g_app.last_frame_height = frame_height;
        g_app.view = {};
        recalc_view();
        InvalidateRect(g_app.window, nullptr, TRUE);
    }

    // Accessibility tools change LISTBOX selection without LBN_SELCHANGE.
    // Treat the control selection as the source of truth so both mouse and
    // accessibility users get the same playback behavior.
    const int timeline_selection = int(SendMessageW(g_app.timeline_list, LB_GETCURSEL, 0, 0));
    if (timeline_selection >= 0 && timeline_selection != g_app.current_timeline &&
        timeline_selection < int(g_app.timelines.size()) && g_app.engine) {
        g_app.current_timeline = timeline_selection;
        g_app.engine->post({Command::Kind::play, g_app.timelines[timeline_selection].label});
    }
    const int variable_selection = int(SendMessageW(g_app.variable_list, LB_GETCURSEL, 0, 0));
    if (variable_selection >= 0 && variable_selection != g_app.current_variable) {
        select_variable(variable_selection);
    }

    if (version != g_app.last_version) {
        g_app.last_version = version;
        RECT area{g_app.clip.left - 4, g_app.clip.top - 4, g_app.clip.right + 4, g_app.clip.bottom + 4};
        InvalidateRect(g_app.window, &area, FALSE);
    }
    const wchar_t* play_label = paused ? L"Play" : L"Pause";
    if (g_app.last_play_label != play_label) {
        g_app.last_play_label = play_label;
        SetWindowTextW(g_app.play_button, play_label);
    }
    if (++g_app.timer_ticks % 8 == 0) update_status();
}

void on_command(WORD id, WORD code, HWND control) {
    switch (id) {
    case kCmdTimelines:
        if (code == LBN_SELCHANGE) {
            const int selection = int(SendMessageW(g_app.timeline_list, LB_GETCURSEL, 0, 0));
            if (selection >= 0 && selection < int(g_app.timelines.size()) && g_app.engine) {
                g_app.current_timeline = selection;
                g_app.engine->post({Command::Kind::play, g_app.timelines[selection].label});
            }
        }
        break;
    case kCmdVariables:
        if (code == LBN_SELCHANGE) {
            select_variable(int(SendMessageW(g_app.variable_list, LB_GETCURSEL, 0, 0)));
        }
        break;
    case kCmdPlay: {
        if (!g_app.engine) break;
        std::lock_guard<std::mutex> lock(g_app.shared.mutex);
        const bool paused = g_app.shared.paused;
        g_app.engine->post({Command::Kind::set_paused, {}, 0, !paused});
        break;
    }
    case kCmdRestart:
        if (!g_app.engine) break;
        g_app.engine->post({Command::Kind::restart, g_app.current_timeline >= 0 && g_app.current_timeline < int(g_app.timelines.size())
                                                       ? g_app.timelines[g_app.current_timeline].label : std::string{}});
        break;
    case kCmdStop:
        if (!g_app.engine) break;
        g_app.engine->post({Command::Kind::stop, {}});
        break;
    case kCmdLoop:
        if (!g_app.engine) break;
        g_app.engine->post({Command::Kind::set_loop, {}, 0,
                            SendMessageW(g_app.loop_check, BM_GETCHECK, 0, 0) == BST_CHECKED});
        break;
    case kCmdFit:
        if (!g_app.engine) break;
        g_app.engine->post({Command::Kind::set_fit, {}, 0,
                            SendMessageW(g_app.fit_check, BM_GETCHECK, 0, 0) == BST_CHECKED});
        break;
    case kCmdModel:
        if (code == CBN_SELCHANGE && !g_app.suppress_model_change) {
            const int selection = int(SendMessageW(g_app.model_combo, CB_GETCURSEL, 0, 0));
            if (selection >= 0 && selection < int(g_app.psb_paths.size()) && selection != g_app.current_model) {
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_WAIT)));
                std::wstring load_error;
                const bool loaded = load_psb(g_app.psb_paths[selection], load_error);
                SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
                if (!loaded) {
                    MessageBoxW(g_app.window, load_error.c_str(), L"Load PSB failed", MB_ICONERROR | MB_OK);
                    g_app.suppress_model_change = true;
                    SendMessageW(g_app.model_combo, CB_SETCURSEL, g_app.current_model, 0);
                    g_app.suppress_model_change = false;
                }
            }
        }
        break;
    case kCmdOpen: {
        wchar_t filename[MAX_PATH]{};
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = g_app.window;
        dialog.lpstrFilter = L"E-mote PSB (*.psb;*.mdf)\0*.psb;*.mdf\0All files (*.*)\0*.*\0";
        dialog.lpstrFile = filename;
        dialog.nMaxFile = MAX_PATH;
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameW(&dialog)) break;
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_WAIT)));
        std::wstring load_error;
        const bool loaded = load_psb(filename, load_error);
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
        if (!loaded) {
            MessageBoxW(g_app.window, load_error.c_str(), L"Load PSB failed", MB_ICONERROR | MB_OK);
        }
        break;
    }
    case kCmdQuit:
        PostMessageW(g_app.window, WM_CLOSE, 0, 0);
        break;
    default:
        if (id >= kCmdPresetFirst && id < kCmdPresetFirst + 6) {
            apply_preset(id - kCmdPresetFirst);
        }
        break;
    }
}

void on_hscroll(HWND control) {
    if (control != g_app.variable_slider || g_app.current_variable < 0) return;
    const int value = int(SendMessageW(g_app.variable_slider, TBM_GETPOS, 0, 0));
    const auto& name = g_app.variables[g_app.current_variable];
    g_app.values[name] = float(value);
    g_app.engine->post({Command::Kind::set_variable, name, float(value)});
    wchar_t text[128];
    swprintf_s(text, L"%hs = %d", name.c_str(), value);
    SetWindowTextW(g_app.variable_value, text);
}

void on_wheel(short delta) {
    if (delta == 0) return;
    g_app.zoom = std::clamp(g_app.zoom * (delta > 0 ? 1.1f : 0.9f), 0.5f, 3.0f);
    recalc_view();
    RECT area{g_app.clip.left - 4, g_app.clip.top - 4, g_app.clip.right + 4, g_app.clip.bottom + 4};
    InvalidateRect(g_app.window, &area, FALSE);
}

void add_list_line(HWND list, const std::wstring& text) {
    SendMessageW(list, LB_ADDSTRING, 0, LPARAM(text.c_str()));
}

void create_controls(HWND window) {
    g_app.window = window;
    g_app.view_window = CreateWindowExW(0, L"SericaGlView", L"",
                                        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                        0, 0, 0, 0, window, nullptr, g_app.instance, nullptr);
    const DWORD static_style = WS_CHILD | WS_VISIBLE | SS_LEFT;
    const DWORD list_style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_BORDER |
                             LBS_NOTIFY | LBS_NOINTEGRALHEIGHT;

    g_app.model_label = CreateWindowExW(0, L"STATIC", L"Model", static_style, 0, 0, 0, 0,
                                        window, nullptr, g_app.instance, nullptr);
    g_app.model_combo = CreateWindowExW(0, L"COMBOBOX", L"",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                                        0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdModel, g_app.instance, nullptr);
    g_app.labels[0] = CreateWindowExW(0, L"STATIC", L"Timelines (click to play)", static_style, 0, 0, 0, 0,
                                      window, nullptr, g_app.instance, nullptr);
    g_app.timeline_list = CreateWindowExW(0, L"LISTBOX", L"", list_style, 0, 0, 0, 0,
                                          window, (HMENU)(INT_PTR)kCmdTimelines, g_app.instance, nullptr);

    g_app.play_button = CreateWindowExW(0, L"BUTTON", L"Play", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                        0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdPlay, g_app.instance, nullptr);
    g_app.restart_button = CreateWindowExW(0, L"BUTTON", L"Restart",
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                           0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdRestart, g_app.instance, nullptr);
    g_app.stop_button = CreateWindowExW(0, L"BUTTON", L"Stop", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                        0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdStop, g_app.instance, nullptr);
    g_app.loop_check = CreateWindowExW(0, L"BUTTON", L"Loop clip",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                       0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdLoop, g_app.instance, nullptr);
    SendMessageW(g_app.loop_check, BM_SETCHECK, BST_CHECKED, 0);
    g_app.fit_check = CreateWindowExW(0, L"BUTTON", L"Fit",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                                      0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdFit, g_app.instance, nullptr);
    SendMessageW(g_app.fit_check, BM_SETCHECK, BST_CHECKED, 0);
    g_app.open_button = CreateWindowExW(0, L"BUTTON", L"Open PSB...",
                                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                        0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdOpen, g_app.instance, nullptr);
    g_app.status = CreateWindowExW(0, L"STATIC", L"Loading...", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   0, 0, 0, 0, window, nullptr, g_app.instance, nullptr);

    g_app.labels[1] = CreateWindowExW(0, L"STATIC", L"Variables", static_style, 0, 0, 0, 0,
                                      window, nullptr, g_app.instance, nullptr);
    g_app.variable_list = CreateWindowExW(0, L"LISTBOX", L"", list_style, 0, 0, 0, 0,
                                          window, (HMENU)(INT_PTR)kCmdVariables, g_app.instance, nullptr);
    g_app.variable_slider = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ,
                                            0, 0, 0, 0, window, (HMENU)(INT_PTR)kCmdVarSlider, g_app.instance, nullptr);
    g_app.variable_value = CreateWindowExW(0, L"STATIC", L"Select a variable", static_style, 0, 0, 0, 0,
                                           window, nullptr, g_app.instance, nullptr);
    g_app.hint = CreateWindowExW(0, L"STATIC",
                                 L"Wheel: zoom\nSpace: play/pause\nR: restart   Esc: quit",
                                 static_style, 0, 0, 0, 0, window, nullptr, g_app.instance, nullptr);

    for (int i = 0; i < 6; ++i) {
        g_app.presets[i] = CreateWindowExW(0, L"BUTTON", kPresetNames[i],
                                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0,
                                           window, (HMENU)(INT_PTR)(kCmdPresetFirst + i), g_app.instance, nullptr);
    }

    for (HWND control : {g_app.model_label, g_app.model_combo, g_app.labels[0], g_app.labels[1],
                         g_app.timeline_list, g_app.play_button,
                         g_app.restart_button, g_app.stop_button, g_app.loop_check, g_app.fit_check,
                         g_app.open_button, g_app.status,
                         g_app.variable_list, g_app.variable_slider, g_app.variable_value, g_app.hint}) {
        set_font(control, g_app.font);
    }
    for (HWND control : g_app.presets) set_font(control, g_app.font);

    SendMessageW(g_app.variable_slider, TBM_SETRANGE, TRUE, MAKELPARAM(-100, 100));
    SendMessageW(g_app.variable_slider, TBM_SETTICFREQ, 20, 0);
    SendMessageW(g_app.variable_slider, TBM_SETPOS, TRUE, 0);
    for (const auto& path : g_app.psb_paths) {
        const auto name = std::filesystem::path(path).filename().wstring();
        SendMessageW(g_app.model_combo, CB_ADDSTRING, 0, LPARAM(name.c_str()));
    }
    if (!g_app.psb_paths.empty()) SendMessageW(g_app.model_combo, CB_SETCURSEL, 0, 0);

    SetWindowTextW(g_app.variable_value, L"Select a variable");
}

LRESULT CALLBACK view_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(window, &ps);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_MOUSEWHEEL:
        PostMessageW(GetParent(window), WM_MOUSEWHEEL, wparam, lparam);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE:
        create_controls(window);
        SetTimer(window, kTimerId, 16, nullptr);
        return 0;
    case WM_SIZE:
        layout(window);
        return 0;
    case WM_TIMER:
        on_timer();
        return 0;
    case WM_PAINT:
        paint(window);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_COMMAND:
        on_command(LOWORD(wparam), HIWORD(wparam), (HWND)lparam);
        return 0;
    case WM_HSCROLL:
        on_hscroll((HWND)lparam);
        return 0;
    case WM_MOUSEWHEEL:
        on_wheel(GET_WHEEL_DELTA_WPARAM(wparam));
        return 0;
    case WM_CLOSE:
        if (g_app.engine) g_app.engine->stop();
        KillTimer(window, kTimerId);
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (g_app.memory_bitmap) {
            SelectObject(g_app.memory_dc, g_app.memory_old_bitmap);
            DeleteObject(g_app.memory_bitmap);
            g_app.memory_bitmap = nullptr;
        }
        if (g_app.memory_dc) {
            DeleteDC(g_app.memory_dc);
            g_app.memory_dc = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wparam;
        SetTextColor(dc, RGB(36, 38, 44));
        SetBkMode(dc, TRANSPARENT);
        return LRESULT(g_app.panel);
    }
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wparam;
        SetTextColor(dc, RGB(24, 26, 32));
        SetBkColor(dc, RGB(255, 255, 255));
        return LRESULT(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_CTLCOLORBTN: {
        HDC dc = (HDC)wparam;
        SetTextColor(dc, RGB(24, 26, 32));
        SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
        return LRESULT(GetSysColorBrush(COLOR_BTNFACE));
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

double timeline_length(const serica::PsbTimeline& timeline) {
    if (timeline.loop_begin >= 0 && timeline.loop_end > timeline.loop_begin)
        return timeline.loop_end - timeline.loop_begin;
    double last = timeline.last_time > 0 ? timeline.last_time : 0;
    for (const auto& track : timeline.variables) {
        if (!track.frames.empty()) last = std::max(last, track.frames.back().time);
    }
    return std::max(1.0, last);
}

std::vector<TimelineMeta> make_timeline_meta(const serica::PsbModel& model) {
    std::vector<TimelineMeta> result;
    for (const auto& timeline : model.timelines) {
        TimelineMeta meta;
        meta.label = timeline.label;
        meta.loop = timeline.loop_begin >= 0 && timeline.loop_end > timeline.loop_begin;
        meta.length = timeline_length(timeline);
        result.push_back(std::move(meta));
    }
    return result;
}

std::vector<std::string> make_variable_list(const serica::PsbModel& model) {
    std::set<std::string> unique;
    if (const auto* list = model.metadata.find("variableList");
        list && list->kind == serica::PsbValue::Kind::array) {
        for (const auto& item : list->array) {
            const auto* label = item.find("label");
            if (label && label->kind == serica::PsbValue::Kind::string) unique.insert(label->string);
        }
    }
    for (const auto& timeline : model.timelines)
        for (const auto& track : timeline.variables) unique.insert(track.label);
    std::vector<std::string> names(unique.begin(), unique.end());
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        const auto rank = [](const std::string& name) {
            if (name.rfind("face_", 0) == 0) return 0;
            if (name.rfind("head_", 0) == 0) return 1;
            if (name.rfind("body_", 0) == 0) return 2;
            if (name.rfind("hair_", 0) == 0) return 3;
            return 4;
        };
        const int ra = rank(a), rb = rank(b);
        return ra != rb ? ra < rb : a < b;
    });
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

void populate_model_lists() {
    SendMessageW(g_app.timeline_list, LB_RESETCONTENT, 0, 0);
    SendMessageW(g_app.variable_list, LB_RESETCONTENT, 0, 0);
    for (const auto& meta : g_app.timelines) {
        wchar_t suffix[64];
        if (meta.loop) swprintf_s(suffix, L"   [loop %.0f]", meta.length);
        else swprintf_s(suffix, L"   %.0f frames", meta.length);
        add_list_line(g_app.timeline_list, utf8_to_wide(meta.label) + suffix);
    }
    for (const auto& name : g_app.variables) add_list_line(g_app.variable_list, utf8_to_wide(name));

    g_app.current_timeline = -1;
    g_app.current_variable = -1;
    if (!g_app.timelines.empty()) {
        SendMessageW(g_app.timeline_list, LB_SETCURSEL, 0, 0);
        g_app.current_timeline = 0;
        if (g_app.engine) g_app.engine->post({Command::Kind::play, g_app.timelines[0].label});
    }
    if (!g_app.variables.empty()) {
        SendMessageW(g_app.variable_list, LB_SETCURSEL, 0, 0);
        select_variable(0);
    } else {
        SetWindowTextW(g_app.variable_value, L"Select a variable");
    }
    g_app.last_status.clear();
    g_app.last_play_label.clear();
}

bool load_psb(const std::wstring& path, std::wstring& error) {
    try {
        const auto bytes = read_file_wide(path);
        serica::PsbParseOptions parse;
        parse.accept_mdf = true;
        std::shared_ptr<serica::PsbModel> model;
        try {
            model = std::make_shared<serica::PsbModel>(serica::read_psb_model(bytes, parse));
        } catch (const std::exception&) {
            // Encrypted v2 needs the per-game seed; unencrypted and v3/v4 work
            // without it. Try plain first so opening decoded samples is safe.
            if (!g_app.seed) throw;
            parse.crypt_seed = g_app.seed;
            model = std::make_shared<serica::PsbModel>(serica::read_psb_model(bytes, parse));
        }
        const unsigned width = g_app.canvas_width ? g_app.canvas_width
            : (model->screen.width ? model->screen.width : 800);
        const unsigned height = g_app.canvas_height ? g_app.canvas_height
            : (model->screen.height ? model->screen.height : 1080);

        if (g_app.engine) {
            g_app.engine->stop();
            g_app.engine.reset();
        }
        g_app.timelines = make_timeline_meta(*model);
        g_app.variables = make_variable_list(*model);
        g_app.values.clear();
        for (const auto& name : g_app.variables) g_app.values[name] = 0.0f;
        {
            std::lock_guard<std::mutex> lock(g_app.shared.mutex);
            g_app.shared.pixels.reset();
            g_app.shared.width = 0;
            g_app.shared.height = 0;
            ++g_app.shared.version;
            g_app.shared.status = L"Loading...";
        }
        g_app.engine = std::make_unique<Engine>(model, g_app.view_window, width, height, g_app.timelines,
                                                &g_app.shared, g_app.gpu, g_app.fit);
        g_app.engine->start();
        populate_model_lists();

        int model_index = -1;
        for (int i = 0; i < int(g_app.psb_paths.size()); ++i) {
            if (g_app.psb_paths[i] == path) { model_index = i; break; }
        }
        if (model_index < 0) {
            model_index = int(g_app.psb_paths.size());
            g_app.psb_paths.push_back(path);
            const auto name = std::filesystem::path(path).filename().wstring();
            SendMessageW(g_app.model_combo, CB_ADDSTRING, 0, LPARAM(name.c_str()));
        }
        g_app.suppress_model_change = true;
        SendMessageW(g_app.model_combo, CB_SETCURSEL, model_index, 0);
        g_app.suppress_model_change = false;
        g_app.current_model = model_index;

        g_app.current_psb = path;
        const auto filename = std::filesystem::path(path).filename().wstring();
        SetWindowTextW(g_app.window, (L"Serica - " + filename).c_str());
        g_app.zoom = 1.0f;
        g_app.last_frame_width = 0;
        g_app.last_frame_height = 0;
        recalc_view();
        InvalidateRect(g_app.window, nullptr, TRUE);
        return true;
    } catch (const std::exception& load_error) {
        error = utf8_to_wide(load_error.what());
        return false;
    }
}

struct Options {
    std::vector<std::wstring> psbs;
    std::optional<std::uint32_t> seed;
    unsigned width = 0;
    unsigned height = 0;
    bool gpu = true;
    bool fit = true;
};

bool parse_options(Options& options, std::wstring& error) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        error = L"CommandLineToArgvW failed";
        return false;
    }
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        const auto value = [&](const wchar_t* option) -> std::wstring {
            if (++i >= argc) {
                error = std::wstring(option) + L" needs a value";
                return {};
            }
            return argv[i];
        };
        if (arg == L"--psb") options.psbs.push_back(value(L"--psb"));
        else if (arg == L"--seed") {
            const auto text = value(L"--seed");
            wchar_t* end = nullptr;
            const auto parsed = std::wcstoull(text.c_str(), &end, 0);
            if (!end || *end != L'\0') {
                error = L"invalid --seed";
                return false;
            }
            options.seed = std::uint32_t(parsed);
        } else if (arg == L"--gpu") {
            options.gpu = true;
        } else if (arg == L"--cpu") {
            options.gpu = false;
        } else if (arg == L"--no-fit") {
            options.fit = false;
        } else if (arg == L"--canvas") {
            const auto text = value(L"--canvas");
            const auto x = text.find(L'x');
            if (x == std::wstring::npos) {
                error = L"--canvas needs WxH";
                return false;
            }
            options.width = unsigned(std::wcstoul(text.substr(0, x).c_str(), nullptr, 10));
            options.height = unsigned(std::wcstoul(text.substr(x + 1).c_str(), nullptr, 10));
        } else {
            error = L"unknown argument " + arg;
            return false;
        }
    }
    LocalFree(argv);
    if (options.psbs.empty()) {
        error = L"usage: serica-player-ui --psb MODEL.psb [--psb MODEL2.psb ...] [--seed 0x...] [--canvas WxH]";
        return false;
    }
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDPIAware();
    INITCOMMONCONTROLSEX common_controls{sizeof(common_controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&common_controls);

    Options options;
    std::wstring error;
    if (!parse_options(options, error)) {
        MessageBoxW(nullptr, error.c_str(), L"serica-player-ui", MB_ICONERROR | MB_OK);
        return 2;
    }

    g_app.instance = instance;
    g_app.font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_app.bold_font = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_app.background = CreateSolidBrush(kWindowBg);
    g_app.panel = CreateSolidBrush(kPanelBg);
    g_app.border = CreateSolidBrush(kBorderColor);
    g_app.psb_paths = options.psbs;
    g_app.seed = options.seed;
    g_app.gpu = options.gpu;
    g_app.fit = options.fit;
    g_app.canvas_width = options.width;
    g_app.canvas_height = options.height;

    WNDCLASSEXW view_class{};
    view_class.cbSize = sizeof(view_class);
    view_class.lpfnWndProc = view_proc;
    view_class.hInstance = instance;
    view_class.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    view_class.lpszClassName = L"SericaGlView";
    RegisterClassExW(&view_class);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = 0;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = g_app.background;
    wc.lpszClassName = L"SericaPlayerWindow";
    RegisterClassExW(&wc);

    RECT window_rect{0, 0, 1360, 900};
    AdjustWindowRect(&window_rect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowExW(0, L"SericaPlayerWindow", L"Serica - YU-RIS E-mote player (v2 sample)",
                                  WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                  window_rect.right - window_rect.left, window_rect.bottom - window_rect.top,
                                  nullptr, nullptr, instance, nullptr);
    if (!window) {
        if (g_app.engine) g_app.engine->stop();
        return 4;
    }

    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    layout(window);
    SetFocus(window);

    {
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_WAIT)));
        std::wstring load_error;
        const bool loaded = load_psb(options.psbs.front(), load_error);
        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
        if (!loaded) {
            MessageBoxW(window, load_error.c_str(), L"Serica load failed", MB_ICONERROR | MB_OK);
            DestroyWindow(window);
            return 3;
        }
    }

    ACCEL accelerators[] = {
        {FVIRTKEY, VK_SPACE, kCmdPlay},
        {FVIRTKEY, 'R', kCmdRestart},
        {FVIRTKEY, VK_ESCAPE, kCmdQuit},
    };
    HACCEL accel = CreateAcceleratorTableW(accelerators, 3);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!TranslateAcceleratorW(window, accel, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    DestroyAcceleratorTable(accel);

    if (g_app.engine) g_app.engine->stop();
    if (g_app.font) DeleteObject(g_app.font);
    if (g_app.bold_font) DeleteObject(g_app.bold_font);
    if (g_app.background) DeleteObject(g_app.background);
    if (g_app.panel) DeleteObject(g_app.panel);
    if (g_app.border) DeleteObject(g_app.border);
    return 0;
}
