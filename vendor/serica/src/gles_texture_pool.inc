// SPDX-License-Identifier: GPL-3.0-or-later
struct RendererToken {};
struct GlesTexturePool;

struct GlesTextureBacking final : GpuRgbaBacking {
    std::weak_ptr<const RendererToken> renderer_token;
    std::weak_ptr<GlesTexturePool> pool;
    mutable GLuint texture = 0;
    mutable GLuint upright_texture = 0;
    unsigned width = 0, height = 0;
    bool pls_storage = false;
    bool target_validated = false;
    mutable bool sampled_in_scene = false;
    std::shared_ptr<std::uint64_t> readback_counter;
    mutable std::vector<unsigned char> retained_cpu_pixels;

    GlesTextureBacking(std::weak_ptr<const RendererToken> token, std::weak_ptr<GlesTexturePool> owner,
                       GLuint tex, unsigned w, unsigned h, bool pls, std::shared_ptr<std::uint64_t> counter = {}) noexcept
        : renderer_token(std::move(token)), pool(std::move(owner)), texture(tex),
          width(w), height(h), pls_storage(pls), readback_counter(std::move(counter)) {}
    ~GlesTextureBacking() override;
    bool content_available() const noexcept override {
        return !retained_cpu_pixels.empty() || (texture && !pool.expired());
    }
    void materialize_rgba(std::vector<unsigned char>& destination) const override;
};

struct GlesTexturePool : std::enable_shared_from_this<GlesTexturePool>, PsbGlesTargets {
    const std::thread::id owner = std::this_thread::get_id();
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    std::shared_ptr<const RendererToken> renderer_token;
    GLuint read_fbo = 0;
    std::vector<unsigned char> read_buffer;

    struct PooledTexture {
        GLuint texture = 0;
        unsigned width = 0, height = 0;
        bool pls_storage = false;
        bool target_validated = false;
    };
    mutable std::mutex mutex;
    std::vector<PooledTexture> retired;
    std::vector<PooledTexture> free_list;
    std::size_t free_bytes = 0;
    std::vector<std::weak_ptr<const GlesTextureBacking>> live_backings;

    // Each pair belongs to this context. Its exact private level-zero RGBA
    // texture stays attached. The pool removes the FBO before deleting or
    // repurposing the texture, including on context evacuation and failure.
    struct CheckedTarget { GLuint texture=0, framebuffer=0; };
    std::array<CheckedTarget,4> checked_targets{};

    bool keep_checked_target(GLuint texture,GLuint framebuffer) noexcept {
        for (auto& held : checked_targets) if (!held.framebuffer) {
            held={texture,framebuffer};
            return true;
        }
        return false;
    }
    GLuint take_checked_target(GLuint texture) noexcept {
        for (auto& held : checked_targets) if (held.texture==texture && held.framebuffer) {
            const auto framebuffer=held.framebuffer;
            held={};
            return framebuffer;
        }
        return 0;
    }
    void delete_pooled_texture(GLuint texture) noexcept {
        if (const auto framebuffer=take_checked_target(texture))
            glDeleteFramebuffers(1,&framebuffer);
        glDeleteTextures(1,&texture);
    }

    GlesTexturePool(EGLDisplay d, EGLSurface s, EGLContext c, std::shared_ptr<const RendererToken> token) noexcept
        : display(d), surface(s), context(c), renderer_token(std::move(token)) {}

    void require_owner() const {
        if (owner != std::this_thread::get_id())
            throw std::logic_error("GLES texture backing requires its context owner thread");
    }

    void reclaim_retired_gl() {
        std::vector<PooledTexture> pending;
        {
            std::lock_guard<std::mutex> lock(mutex);
            pending.swap(retired);
        }
        live_backings.erase(
            std::remove_if(live_backings.begin(), live_backings.end(),
                           [](const auto& w) { return w.expired(); }),
            live_backings.end());
        constexpr std::size_t max_free_count = 16;
        constexpr std::size_t max_free_bytes = 128u << 20;
        for (auto& item : pending) {
            if (!item.texture) continue;
            const auto bytes = std::size_t(item.width) * item.height * 4;
            if (free_list.size() < max_free_count && bytes <= max_free_bytes - free_bytes) {
                free_list.push_back(item);
                free_bytes += bytes;
            } else {
                delete_pooled_texture(item.texture);
            }
        }
    }

    GLuint try_acquire_gl(unsigned width, unsigned height, bool pls_storage, GLuint* framebuffer = nullptr, bool* validated = nullptr) {
        reclaim_retired_gl();
        auto selected = free_list.end();
        for (auto it = free_list.begin(); it != free_list.end(); ++it) {
            if (it->width != width || it->height != height || it->pls_storage != pls_storage) continue;
            if (selected == free_list.end()) selected = it;
            const bool checked = std::any_of(checked_targets.begin(), checked_targets.end(),
                [name = it->texture](const CheckedTarget& target) {
                    return target.texture == name && target.framebuffer;
                });
            if (checked == (framebuffer != nullptr)) {
                selected = it;
                break;
            }
        }
        if (selected == free_list.end()) return 0;
        const GLuint name = selected->texture;
        if (validated) *validated = selected->target_validated;
        const auto checked = take_checked_target(name);
        if (framebuffer) *framebuffer = checked;
        else if (checked) glDeleteFramebuffers(1, &checked);
        free_bytes -= std::size_t(width) * height * 4;
        free_list.erase(selected);
        glBindTexture(GL_TEXTURE_2D, name);
        texture_parameters();
        return name;
    }

    std::shared_ptr<const GlesTextureBacking> wrap_gl(GLuint texture, unsigned width, unsigned height,
                                                      bool pls_storage, std::shared_ptr<std::uint64_t> readback_counter = {}, bool validated = false) {
        // Ownership transfers on entry, including an allocation failure
        // before the weak registry entry is installed.
        struct Unpublished {
            GlesTexturePool& pool;
            GLuint name;
            ~Unpublished(){if (name) pool.delete_pooled_texture(name);}
        } held{*this,texture};
        reclaim_retired_gl();
        auto backing = std::make_shared<GlesTextureBacking>(
            renderer_token, weak_from_this(), 0, width, height, pls_storage, readback_counter);
        live_backings.push_back(backing);
        backing->texture=std::exchange(held.name,GLuint(0));
        backing->target_validated = validated;
        return backing;
    }

    void read_texture_gl(GLuint tex, unsigned width, unsigned height,
                         std::vector<unsigned char>& destination, std::uint64_t* counter) {
        if (!read_fbo) {
            glGenFramebuffers(1, &read_fbo);
            if (!read_fbo) throw std::runtime_error("GL returned backing read FBO zero");
        }
        GLint prev_fbo = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, read_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
            throw std::runtime_error("incomplete GLES backing readback FBO");
        }
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        const auto stride = std::size_t(width) * 4, bytes = stride * height;
        if (read_buffer.size() != bytes) read_buffer.resize(bytes);
        glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                     GL_RGBA, GL_UNSIGNED_BYTE, read_buffer.data());
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
        gl_check("read GLES backing RGBA frame");
        if (counter) *counter += bytes;
        std::vector<unsigned char> flipped(bytes);
        for (unsigned y = 0; y < height; ++y)
            std::memcpy(flipped.data() + y * stride, read_buffer.data() + (height - 1 - y) * stride, stride);
        destination.swap(flipped);
    }

    void evacuate_backing_gl(const GlesTextureBacking& backing) {
        if (!backing.texture && !backing.upright_texture) return;
        if (backing.texture && backing.retained_cpu_pixels.empty()) {
            read_texture_gl(backing.texture, backing.width, backing.height,
                            backing.retained_cpu_pixels, backing.readback_counter.get());
        }
        if (backing.texture) {
            delete_pooled_texture(backing.texture);
            backing.texture = 0;
        }
        if (backing.upright_texture) {
            delete_pooled_texture(backing.upright_texture);
            backing.upright_texture = 0;
        }
        backing.sampled_in_scene = false;
    }

unsigned acquire(unsigned width, unsigned height, bool pls, bool& validated) override {
        return try_acquire_gl(width, height, pls, nullptr, &validated);
    }
    std::shared_ptr<const GpuRgbaBacking> adopt(unsigned texture, unsigned width, unsigned height,
        bool pls, bool validated, std::shared_ptr<std::uint64_t> read_bytes) override {
        return wrap_gl(texture, width, height, pls, std::move(read_bytes), validated);
    }

    void evacuate_all_gl() {
        for (const auto& weak : live_backings) {
            if (const auto backing = weak.lock()) {
                evacuate_backing_gl(*backing);
            }
        }
        live_backings.clear();
        std::vector<PooledTexture> pending;
        {
            std::lock_guard<std::mutex> lock(mutex);
            pending.swap(retired);
        }
        for (auto& item : pending)
            if (item.texture) delete_pooled_texture(item.texture);
        for (auto& item : free_list)
            if (item.texture) delete_pooled_texture(item.texture);
        free_list.clear();
        free_bytes = 0;
        if (read_fbo) {
            glDeleteFramebuffers(1, &read_fbo);
            read_fbo = 0;
        }
        std::vector<unsigned char>{}.swap(read_buffer);
    }
};

inline GlesTextureBacking::~GlesTextureBacking() {
    if (!texture && !upright_texture) return;
    if (const auto owner = pool.lock()) {
        std::lock_guard<std::mutex> lock(owner->mutex);
        if (texture) owner->retired.push_back({texture, width, height, pls_storage, target_validated});
        if (upright_texture) owner->retired.push_back({upright_texture, width, height, false});
    }
    texture = 0;
    upright_texture = 0;
}

inline void GlesTextureBacking::materialize_rgba(std::vector<unsigned char>& destination) const {
    if (!retained_cpu_pixels.empty()) {
        destination = retained_cpu_pixels;
        return;
    }
    const auto owner = pool.lock();
    if (!owner || !texture)
        throw std::logic_error("GLES texture backing has retired before CPU materialization");
    owner->require_owner();
    CurrentScope current(owner->display);
    current.bind(owner->surface, owner->context);
    owner->read_texture_gl(texture, width, height, retained_cpu_pixels, readback_counter.get());
    current.finish();
    destination = retained_cpu_pixels;
}

