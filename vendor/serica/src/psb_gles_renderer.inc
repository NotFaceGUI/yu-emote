// SPDX-License-Identifier: GPL-3.0-or-later
// Included in gles_renderer.cpp, within its anonymous namespace. Device
// objects are created/released only while the owning EGL context is current.
#include "psb_gles_shader.inc"

struct PsbPls {
    using Plane = void (GL_APIENTRY*)(GLint,GLuint,GLint,GLint);
    using Clear = void (GL_APIENTRY*)(GLint,const GLfloat*);
    using Operation = void (GL_APIENTRY*)(GLsizei,const GLenum*);
    using Storage = void (GL_APIENTRY*)(GLenum,GLsizei,GLenum,GLsizei,GLsizei);
    Plane plane=nullptr;
    Clear clear=nullptr;
    Operation begin=nullptr,end=nullptr;
    Storage storage=nullptr;
    bool select(const std::string& version) {
        // This deployed ANGLE ABI takes four arguments to the plane command.
        // Later builds use a different signature under the same symbol name.
        if (version.find("890b5d8fa298")==std::string::npos ||
            !extension(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS)),
                       "GL_ANGLE_shader_pixel_local_storage_coherent")) return false;
        plane=reinterpret_cast<Plane>(eglGetProcAddress("glFramebufferTexturePixelLocalStorageANGLE"));
        clear=reinterpret_cast<Clear>(eglGetProcAddress("glFramebufferPixelLocalClearValuefvANGLE"));
        begin=reinterpret_cast<Operation>(eglGetProcAddress("glBeginPixelLocalStorageANGLE"));
        end=reinterpret_cast<Operation>(eglGetProcAddress("glEndPixelLocalStorageANGLE"));
        storage=reinterpret_cast<Storage>(eglGetProcAddress("glTexStorage2D"));
        return plane && clear && begin && end && storage;
    }
    static constexpr GLenum zero=0x96e3,clear_op=0x96e4,load=0x96e5,store=0x96e6,rgba8=0x8058;
};

// The explicit Lua draw borrows a caller framebuffer, so restore the state
// touched by PSB's private scratch passes before returning to that caller.
struct PsbCurrentTarget {
    static constexpr std::array flags{GL_BLEND, GL_DITHER, GL_CULL_FACE, GL_SCISSOR_TEST, GL_DEPTH_TEST,
                                      GL_STENCIL_TEST, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE};
    static constexpr GLenum vertex_array_binding = 0x85b5, sampler_binding = 0x8919,
                            rasterizer_discard = 0x8c89, pixel_pack_buffer = 0x88eb,
                            pixel_unpack_buffer = 0x88ec, pixel_pack_binding = 0x88ed,
                            pixel_unpack_binding = 0x88ef;
    // UNPACK/PACK alignment, then the ES3 row lengths and skip coordinates.
    static constexpr std::array<GLenum, 8> pixel_store{
        GL_UNPACK_ALIGNMENT, GL_PACK_ALIGNMENT, 0x0cf2, 0x0cf3, 0x0cf4, 0x0d02, 0x0d03, 0x0d04};
    using GenArrays = void (GL_APIENTRY*)(GLsizei, GLuint*);
    using BindArray = void (GL_APIENTRY*)(GLuint);
    using DeleteArrays = void (GL_APIENTRY*)(GLsizei, const GLuint*);
    using BindSampler = void (GL_APIENTRY*)(GLuint, GLuint);
    std::array<GLboolean, flags.size()> enabled{};
    std::array<GLboolean, 4> color_mask{};
    std::array<GLfloat, 4> clear{};
    std::array<GLint, 4> viewport{}, scissor{};
    std::array<GLint, pixel_store.size()> pixel_store_before{};
    std::array<GLint, 32> textures{}, samplers{};
    unsigned units;
    GLint framebuffer = 0, read_framebuffer = 0, renderbuffer = 0, program = 0, texture = 0;
    GLint array_buffer = 0, index_buffer = 0, pack_buffer = 0, unpack_buffer = 0;
    GLint vertex_enabled = 0, vertex_buffer = 0, vertex_size = 0, vertex_stride = 0;
    GLint vertex_type = 0, vertex_normalized = 0;
    void* vertex_pointer = nullptr;
    struct ColorAttribute {
        GLint enabled=0,buffer=0,size=4,stride=0,type=GL_FLOAT,normalized=0;
        void* pointer=nullptr;
    };
    std::optional<ColorAttribute> color_attribute;
    GLint vertex_array = 0;
    GLuint private_array = 0;
    BindArray bind_array = nullptr;
    DeleteArrays delete_arrays = nullptr;
    BindSampler bind_sampler = nullptr;
    bool es3 = false, discard_enabled = false;

    explicit PsbCurrentTarget(unsigned used_units, bool touches_color=false) : units(used_units) {
        if (units > textures.size()) throw std::logic_error("too many borrowed PSB texture units");
        const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
        es3 = version && std::strncmp(version, "OpenGL ES 3.", 12) == 0;
        GenArrays gen_arrays = nullptr;
        if (es3) {
            gen_arrays = reinterpret_cast<GenArrays>(eglGetProcAddress("glGenVertexArrays"));
            bind_array = reinterpret_cast<BindArray>(eglGetProcAddress("glBindVertexArray"));
            delete_arrays = reinterpret_cast<DeleteArrays>(eglGetProcAddress("glDeleteVertexArrays"));
            bind_sampler = reinterpret_cast<BindSampler>(eglGetProcAddress("glBindSampler"));
            if (!gen_arrays || !bind_array || !delete_arrays || !bind_sampler)
                throw std::runtime_error("incomplete GLES3 entry points for a borrowed PSB target");
            glGetIntegerv(vertex_array_binding, &vertex_array);
            glGetIntegerv(pixel_pack_binding, &pack_buffer);
            glGetIntegerv(pixel_unpack_binding, &unpack_buffer);
            discard_enabled = glIsEnabled(rasterizer_discard);
        }
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
        if (es3) glGetIntegerv(0x8caa, &read_framebuffer); // GL_READ_FRAMEBUFFER_BINDING
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VIEWPORT, viewport.data());
        glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
        for (std::size_t i = 0; i < (es3 ? pixel_store.size() : 2); ++i)
            glGetIntegerv(pixel_store[i], &pixel_store_before[i]);
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clear.data());
        glGetBooleanv(GL_COLOR_WRITEMASK, color_mask.data());
        for (unsigned i = 0; i < flags.size(); ++i) enabled[i] = glIsEnabled(flags[i]);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &texture);
        for (unsigned i = 0; i < units; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &textures[i]);
            if (es3) glGetIntegerv(sampler_binding, &samplers[i]);
        }
        glActiveTexture(texture);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer);
        if (!es3) {
            glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &index_buffer);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &vertex_enabled);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &vertex_buffer);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &vertex_size);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &vertex_stride);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &vertex_type);
            glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &vertex_normalized);
            glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &vertex_pointer);
            if (touches_color) {
                auto& a=color_attribute.emplace();
                glGetVertexAttribiv(1,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&a.enabled);
                glGetVertexAttribiv(1,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&a.buffer);
                glGetVertexAttribiv(1,GL_VERTEX_ATTRIB_ARRAY_SIZE,&a.size);
                glGetVertexAttribiv(1,GL_VERTEX_ATTRIB_ARRAY_STRIDE,&a.stride);
                glGetVertexAttribiv(1,GL_VERTEX_ATTRIB_ARRAY_TYPE,&a.type);
                glGetVertexAttribiv(1,GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&a.normalized);
                glGetVertexAttribPointerv(1,GL_VERTEX_ATTRIB_ARRAY_POINTER,&a.pointer);
            }
            return;
        }

        gen_arrays(1, &private_array);
        try {
            gl_check("allocate PSB scratch vertex array");
            if (!private_array) throw std::runtime_error("GL returned PSB scratch vertex array zero");
            bind_array(private_array);
            glBindBuffer(pixel_pack_buffer, 0);
            glBindBuffer(pixel_unpack_buffer, 0);
            for (std::size_t i = 2; i < pixel_store.size(); ++i) glPixelStorei(pixel_store[i], 0);
            for (unsigned i = 0; i < units; ++i) bind_sampler(i, 0);
            glDisable(rasterizer_discard);
            gl_check("isolate borrowed GLES3 state for PSB");
        } catch (...) {
            restore();
            throw;
        }
    }
    ~PsbCurrentTarget() { restore(); }

    void restore() const noexcept {
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        if (es3) glBindFramebuffer(0x8ca8, read_framebuffer); // GL_READ_FRAMEBUFFER
        glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
        glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
        glClearColor(clear[0], clear[1], clear[2], clear[3]);
        for (std::size_t i = 0; i < (es3 ? pixel_store.size() : 2); ++i)
            glPixelStorei(pixel_store[i], pixel_store_before[i]);
        for (unsigned i = 0; i < flags.size(); ++i) {
            if (enabled[i]) glEnable(flags[i]);
            else glDisable(flags[i]);
        }
        for (unsigned i = 0; i < units; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            if (es3) bind_sampler(i, samplers[i]);
        }
        glActiveTexture(texture);
        if (es3) {
            bind_array(vertex_array);
            if (private_array) delete_arrays(1, &private_array);
            glBindBuffer(pixel_pack_buffer, pack_buffer);
            glBindBuffer(pixel_unpack_buffer, unpack_buffer);
            if (discard_enabled) glEnable(rasterizer_discard);
            else glDisable(rasterizer_discard);
        } else {
            glBindBuffer(GL_ARRAY_BUFFER, vertex_buffer);
            glVertexAttribPointer(0, vertex_size, vertex_type, vertex_normalized, vertex_stride, vertex_pointer);
            if (vertex_enabled) glEnableVertexAttribArray(0);
            else glDisableVertexAttribArray(0);
            if (color_attribute) {
                const auto& a=*color_attribute;
                glBindBuffer(GL_ARRAY_BUFFER,a.buffer);
                glVertexAttribPointer(1,a.size,a.type,a.normalized,a.stride,a.pointer);
                if (a.enabled) glEnableVertexAttribArray(1);
                else glDisableVertexAttribArray(1);
            }
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer);
        }
        glBindBuffer(GL_ARRAY_BUFFER, array_buffer);
        glUseProgram(program);
    }
    PsbCurrentTarget(const PsbCurrentTarget&) = delete;
    PsbCurrentTarget& operator=(const PsbCurrentTarget&) = delete;
};

struct PsbGlesDevice {
    using Plan=psb::GpuFramePlan;
    using Mesh=psb::GpuMesh;
    using Op=psb::GpuOp;
    struct Vertex { GLfloat x, y, u, v; };
    static_assert(sizeof(Vertex)==16, "uniform-color meshes upload four floats per vertex");
    const EGLDisplay display;
    const EGLSurface surface;
    const EGLContext context;
    const std::thread::id owner=std::this_thread::get_id();
    const GLint max_texture;
    const std::array<GLint,2> max_viewport;
    const unsigned clip_slots;
    static constexpr GLenum bc3_format = 0x83f3; // GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
    bool supports_bc3 = false;
    bool batch_backdrop = false;
    bool framebuffer_fetch = false;
    bool use_pls=false,active=false,had_color_target=false;
    PsbPls pls;
    GLuint program=0,vbo=0,fbo=0,read_fbo=0,color=0,back=0;
    GLuint copy_program=0;
    GLuint gradient_program=0, color_buffer=0;
    bool gradient_active=false, color_attribute_used=false;
    GLuint bound_target=0;
    unsigned width=0,height=0,bound_clip_count=0;
    struct IndexBuffer {
        psb::MeshGrid grid;
        GLuint buffer;
        std::size_t bytes;
    };
    static constexpr std::size_t max_index_buffers = 64;
    static constexpr std::size_t max_index_bytes = 1024 * 1024;
    static_assert(6 * psb::max_mesh_divisions * psb::max_mesh_divisions * sizeof(GLushort)
                  <= max_index_bytes);
    std::vector<IndexBuffer> index_buffers;
    std::size_t index_bytes = 0;
    std::vector<Vertex> packed_vertices;
    std::vector<std::size_t> vertex_offsets;
    struct MaskTarget {
        GLuint texture;
        bool validated = false;
    };
    std::vector<MaskTarget> masks;
    bool color_validated = false;
    std::vector<unsigned char> read_buffer;
    std::shared_ptr<PsbGlesTargets> output_targets;
    std::shared_ptr<std::uint64_t> backing_read_bytes = std::make_shared<std::uint64_t>(0);
    struct Uniforms {
        GLint canvas=-1,tile=-1,gain=-1,atlas_size=-1,gray=-1,opacity=-1,op=-1,clip_count=-1,mask=-1,smoothing=-1;
        GLint compressed_atlas = -1;
        GLint capture=-1,mosaic=-1,blur_axis=-1,blur_offsets=-1,blur_weights=-1;
    } u, uniform_material, gradient_material;
    struct Atlas {
        std::weak_ptr<const PsbTexture> texture;
        GLuint id=0;
        std::size_t bytes=0;
        std::uint64_t used=0;
    };
    std::vector<Atlas> atlases;
    PsbGpuStats counters{};
    std::uint64_t serial=0;
    std::size_t texture_bytes=0;
    PsbGlesDevice(EGLDisplay d,EGLSurface s,EGLContext c,GLint texture,std::array<GLint,2> viewport,GLint units)
        :display(d),surface(s),context(c),max_texture(texture),max_viewport(viewport),
         clip_slots(static_cast<unsigned>(std::min(units-2,30))) {}
    void require_owner() const {
        if(owner!=std::this_thread::get_id())throw std::logic_error("PSB GLES device requires its context owner thread");
    }
    static unsigned mask_unit(unsigned i) { return i==0 ? 1 : i+2; } // atlas=0, first mask=1, backdrop=2
    // A driver which advertises EXT fetch may still reject this shader. Keep
    // allocation and context failures distinct from a shader language rejection.
    GLuint link_mesh_program(bool fetch, bool gradient=false) const {
        Shader vert(GL_VERTEX_SHADER,psb_vertex_shader(use_pls,gradient));
        Shader frag(GL_FRAGMENT_SHADER,psb_fragment_shader(use_pls,clip_slots,fetch,gradient));
        const GLuint result=glCreateProgram();
        if (!result) { gl_check("create PSB mesh program"); throw std::runtime_error("missing PSB mesh program"); }
        try {
            glAttachShader(result,vert.name);
            glAttachShader(result,frag.name);
            glBindAttribLocation(result,0,"meshVertex");
            if (gradient) glBindAttribLocation(result,1,"meshColor");
            glLinkProgram(result);
            gl_check("link PSB mesh program");
            GLint linked=0;
            glGetProgramiv(result,GL_LINK_STATUS,&linked);
            if (!linked) {
                char log[2048]{};
                glGetProgramInfoLog(result,sizeof(log),nullptr,log);
                throw ShaderRejected(std::string("PSB GLES mesh program link failed: ")+log);
            }
            return result;
        } catch (...) { glDeleteProgram(result); throw; }
    }
    void initialize(const std::string& version,bool allow_pls) {
        use_pls=allow_pls && pls.select(version);
        GLint compressed_count = 0;
        glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &compressed_count);
        if (compressed_count > 0) {
            std::vector<GLint> compressed_formats(static_cast<std::size_t>(compressed_count));
            glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, compressed_formats.data());
            supports_bc3 = std::find(compressed_formats.begin(), compressed_formats.end(), bc3_format)
                != compressed_formats.end();
        }
        GLint range[2]{},precision=0;
        glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER,GL_HIGH_FLOAT,range,&precision);
        if(precision<16)throw std::runtime_error("PSB GLES needs highp fragment arithmetic");
        if (allow_pls && !use_pls && extension(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS)),
                                                "GL_EXT_shader_framebuffer_fetch")) {
            try {
                program=link_mesh_program(true);
                framebuffer_fetch=true;
            } catch (const ShaderRejected&) {
                // Coherent fetch is optional. Compile the portable backdrop shader below.
            }
        }
        if (!program) program=link_mesh_program(false);
        if (!use_pls) {
            GLint subpixel = 0;
            glGetIntegerv(GL_SUBPIXEL_BITS, &subpixel);
            glGetShaderPrecisionFormat(GL_VERTEX_SHADER, GL_HIGH_FLOAT, range, &precision);
            batch_backdrop = subpixel >= 4 && precision >= 23;
        }
        uniform_material=uniform_locations(program);
        u=uniform_material;
        glGenBuffers(1,&vbo);glGenFramebuffers(1,&fbo);glGenFramebuffers(1,&read_fbo);
        gl_check("initialize PSB GLES resources");
        if(!program || !vbo || !fbo || !read_fbo)throw std::runtime_error("missing PSB GLES object");
    }
    Uniforms uniform_locations(GLuint shader) const {
        glUseProgram(shader);
        Uniforms u;
        auto loc=[&](const char* name){return glGetUniformLocation(shader,name);};
        u.canvas=loc("canvas");u.tile=loc("tile");u.gain=loc("gain");u.atlas_size=loc("atlasSize");
        u.gray=loc("gray");u.opacity=loc("opacity");u.op=loc("op");u.clip_count=loc("clipCount");
        u.mask=loc("maskDraw");u.smoothing=loc("smoothing");
        u.compressed_atlas = loc("compressedAtlas");
        u.capture=loc("captureRect");u.mosaic=loc("mosaic");u.blur_axis=loc("blurAxis");
        u.blur_offsets=loc("blurOffsets");u.blur_weights=loc("blurWeights");
        glUniform1i(loc("atlas"),0);
        glUniform1i(loc("backdrop"),2);
        for(unsigned i=0;i<clip_slots;++i)glUniform1i(loc(("clip"+std::to_string(i)).c_str()),mask_unit(i));
        return u;
    }
    static void delete_texture(GLuint& name) noexcept {if(name)glDeleteTextures(1,&name);name=0;}
    void release_color() noexcept {
        delete_texture(color);
        color_validated = false;
    }
    void release() noexcept {
        for(auto& a:atlases)delete_texture(a.id);
        atlases.clear();texture_bytes=0;
        for (auto& mask : masks) delete_texture(mask.texture);
        masks.clear();release_color();delete_texture(back);
        std::vector<unsigned char>{}.swap(read_buffer);
        if(vbo)glDeleteBuffers(1,&vbo);
        if(color_buffer)glDeleteBuffers(1,&color_buffer);
        clear_index_buffers();
        if(fbo)glDeleteFramebuffers(1,&fbo);
        if(read_fbo)glDeleteFramebuffers(1,&read_fbo);
        if (program || copy_program || gradient_program) {
            GLint in_use = 0;
            glGetIntegerv(GL_CURRENT_PROGRAM, &in_use);
            if (in_use && (static_cast<GLuint>(in_use) == program ||
                           static_cast<GLuint>(in_use) == copy_program || static_cast<GLuint>(in_use) == gradient_program))
                glUseProgram(0);
        }
        if(gradient_program) glDeleteProgram(gradient_program);
        gradient_program=color_buffer=0;
        gradient_active=color_attribute_used=false;
        if(program)glDeleteProgram(program);
        if(copy_program)glDeleteProgram(copy_program);
        copy_program=0;
        program=vbo=fbo=read_fbo=0;
    }
    GLuint texture(unsigned w, unsigned h, const unsigned char* data, bool target,
                   std::size_t compressed_size = 0) {
        GLuint id=0;glGenTextures(1,&id);
        try {
            if(!id)throw std::runtime_error("PSB GLES returned texture zero");
            glBindTexture(GL_TEXTURE_2D,id);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            if (compressed_size) {
                glCompressedTexImage2D(GL_TEXTURE_2D, 0, bc3_format, w, h, 0,
                                       static_cast<GLsizei>(compressed_size), data);
            } else if (use_pls && target) pls.storage(GL_TEXTURE_2D, 1, PsbPls::rgba8, w, h);
            else glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,data);
            gl_check("allocate/upload PSB GLES texture");
            return id;
        }catch(...){delete_texture(id);throw;}
    }
    void remove_atlas(std::size_t i) {
        auto& a=atlases.at(i);delete_texture(a.id);texture_bytes-=a.bytes;atlases.erase(atlases.begin()+i);
    }
    std::vector<unsigned char> validate(const Plan& p,MutableRgbaPixels dst,const RenderLimits& limits) const {
        const auto w=p.width,h=p.height;
        if(!p.model||!w||!h||w>limits.max_dimension||h>limits.max_dimension
           ||w>unsigned(max_texture)||h>unsigned(max_texture)||w>unsigned(max_viewport[0])||h>unsigned(max_viewport[1])
           ||std::size_t(w)>limits.max_frame_bytes/4/h)throw std::length_error("PSB GLES canvas exceeds device or renderer limits");
        if(!dst.data||dst.width!=w||dst.height!=h||dst.row_bytes<std::size_t(w)*4||dst.row_bytes>dst.size/h)
            throw std::invalid_argument("invalid PSB GLES RGBA output");
        if(p.mask_count>128 || (p.mask_count && std::size_t(w)*h>(64u<<20)/p.mask_count)
           ||p.meshes.size()>std::min<std::size_t>(4096,limits.max_commands)
           ||p.ops.size()>65536+4096+256 || p.coverage_work>(128ull<<20))
            throw std::length_error("PSB GLES plan exceeds draw/mask limits");
        std::size_t spatial_count = 0;
        for(const auto& mesh:p.meshes) {
            if(!mesh.grid.x||!mesh.grid.y||mesh.grid.x>psb::max_mesh_divisions||mesh.grid.y>psb::max_mesh_divisions
                ||mesh.vertices.size()!=mesh.grid.point_count()
                ||(!mesh.vertex_colors.empty() && mesh.vertex_colors.size()!=mesh.vertices.size())
               ||mesh.atlas>=p.atlases.size()||mesh.clips.size()>clip_slots
               ||(mesh.blend_mode>4 && (mesh.blend_mode<256 || mesh.blend_mode>psb::blur_mode)))
                throw std::invalid_argument("unsupported PSB GLES mesh dimensions, masks or blend mode");
            const auto& atlas=p.atlases[mesh.atlas];
            if (!atlas) throw std::invalid_argument("missing PSB GLES atlas");
            const auto& t=*atlas;
            if(!mesh.width||!mesh.height||mesh.width>t.width||mesh.height>t.height
               ||mesh.left>t.width-mesh.width||mesh.top>t.height-mesh.height)
                throw std::invalid_argument("PSB GLES icon outside atlas");
            auto finite=[](double v){return std::isfinite(v) && std::abs(v)<=std::numeric_limits<float>::max();};
            for(const auto& v:mesh.vertices)if(!finite(v.x)||!finite(v.y)||!finite(v.u)||!finite(v.v))
                throw std::invalid_argument("invalid PSB GLES vertex");
            for(double gain:mesh.gain)if(!finite(gain))throw std::invalid_argument("invalid PSB GLES gain");
            if(!finite(mesh.grayscale)||!finite(mesh.opacity))throw std::invalid_argument("invalid PSB GLES opacity/gray");
            spatial_count += mesh.spatial_passes.size();
            if (spatial_count > psb::maximum_spatial_passes)
                throw std::length_error("PSB GLES spatial pass budget exceeded");
            for (const auto& pass : mesh.spatial_passes) {
                if (!psb::spatial_mode(mesh.blend_mode) || pass.left >= pass.right || pass.right > w ||
                    pass.top >= pass.bottom || pass.bottom > h)
                    throw std::invalid_argument("invalid PSB GLES spatial capture");
                if (mesh.blend_mode == psb::mosaic_mode) {
                    if (!finite(pass.mosaic_cell) || pass.mosaic_cell <= 0 ||
                        !std::all_of(pass.mosaic_phase.begin(), pass.mosaic_phase.end(), finite))
                        throw std::invalid_argument("invalid PSB GLES mosaic grid");
                } else if (pass.blur_kernel >= 5) {
                    throw std::invalid_argument("invalid PSB GLES blur kernel");
                }
            }
        }
        std::vector<unsigned char> done(p.mask_count);
        std::vector<unsigned> stack;
        for(const auto& op:p.ops){
            if(op.kind==Op::Kind::clear_mask) {
                if(op.mask>=done.size()||done[op.mask])throw std::invalid_argument("duplicate/invalid PSB mask clear");
                done[op.mask]=1;stack.push_back(op.mask);
            }else if(op.kind==Op::Kind::end_mask){
                if(stack.empty()||stack.back()!=op.mask)throw std::invalid_argument("unbalanced PSB mask end");
                done[op.mask]=2;stack.pop_back();
            }else {
                if(op.kind==Op::Kind::draw_color){if(!stack.empty())throw std::invalid_argument("color draw within unfinished mask");}
                else if(op.kind!=Op::Kind::draw_mask||stack.empty()||stack.back()!=op.mask)
                    throw std::invalid_argument("wrong PSB mask target");
                for(auto id:p.meshes.at(op.mesh).clips)
                    if(id>=done.size()||done[id]!=2)throw std::invalid_argument("PSB GLES mask sampled before completion");
            }
        }
        if(!stack.empty())throw std::invalid_argument("incomplete PSB mask");
        return done;
    }
    static bool has_spatial(const Plan& p) {
        return std::any_of(p.meshes.begin(), p.meshes.end(),
            [](const Mesh& mesh) { return !mesh.spatial_passes.empty(); });
    }
    bool can_upload_bc3(const PsbTexture& texture) const noexcept {
        return supports_bc3 && !texture.bc3.empty() && texture.width % 4 == 0 && texture.height % 4 == 0;
    }
    std::vector<GLuint> prepare_textures(const Plan& p,const RenderLimits& limits,
                                         const std::vector<unsigned char>& used_masks) {
        const bool needs_backdrop = (!use_pls && !framebuffer_fetch) || has_spatial(p);
        const std::size_t targets=1+p.mask_count+unsigned(needs_backdrop);
        const auto limit=limits.max_texture_bytes;
        const auto frame_bytes=std::size_t(p.width)*p.height*4;
        if(targets>limits.max_textures || p.atlases.size()>limits.max_textures-targets || frame_bytes>limit/targets)
            throw std::length_error("PSB GLES targets exceed texture budget");
        const auto rt_bytes=frame_bytes*targets;
        std::set<const PsbTexture*> keys;
        std::size_t referenced=0,missing=0,missing_count=0;
        for(const auto& atlas:p.atlases) {
            if(!atlas || !keys.insert(atlas.get()).second)throw std::invalid_argument("missing or duplicate PSB atlas");
            const auto& t=*atlas;
            if(t.width>unsigned(max_texture)||t.height>unsigned(max_texture))
                throw std::length_error("invalid/oversized PSB GLES atlas");
            const auto bytes=psb_texture_rgba_bytes(t);
            if(bytes>limit-rt_bytes-referenced)
                throw std::length_error("PSB GLES frame exceeds texture budget (targets="
                    + std::to_string(rt_bytes) + ", atlases=" + std::to_string(referenced + bytes)
                    + ", limit=" + std::to_string(limit) + ")");
            referenced+=bytes;
            const auto it=std::find_if(atlases.begin(),atlases.end(),[&](const auto& a){return a.texture.lock()==atlas;});
            if(it==atlases.end()){missing+=bytes;++missing_count;}
        }
        for(std::size_t i=atlases.size();i--;)if(atlases[i].texture.expired())remove_atlas(i);
        while(texture_bytes+missing>limit-rt_bytes || atlases.size()+missing_count>limits.max_textures-targets) {
            auto victim=atlases.end();
            for(auto it=atlases.begin();it!=atlases.end();++it)
                if(!keys.count(it->texture.lock().get())
                   && (victim==atlases.end()||it->used<victim->used))victim=it;
            if(victim==atlases.end())throw std::length_error("PSB GLES atlas admission failed");
            remove_atlas(static_cast<std::size_t>(victim-atlases.begin()));
        }
        if(width!=p.width||height!=p.height) {
            for (auto& mask : masks) delete_texture(mask.texture);
            masks.clear();release_color();delete_texture(back);
            width=p.width;height=p.height;had_color_target=false;
        }
        // Retain compatible tail slots only with the capacity left after
        // admitting the whole current plan and its resident atlases.
        auto spare_masks = std::min(limits.max_textures - targets - atlases.size() - missing_count,
                                    (limit - rt_bytes - texture_bytes - missing) / frame_bytes);
        for (std::size_t i = p.mask_count; i < masks.size(); ++i) {
            auto& mask = masks[i];
            if (!mask.texture) continue;
            if (spare_masks) {
                --spare_masks;
            } else {
                delete_texture(mask.texture);
                mask.validated = false;
            }
        }
        while (masks.size() > p.mask_count && !masks.back().texture) masks.pop_back();
        if(!color) {
            color_validated = false;
            if (output_targets)
                color = output_targets->acquire(width, height, use_pls, color_validated);
            if(!color) color=texture(width,height,nullptr,true);
        }
        if (!needs_backdrop) delete_texture(back);
        else if (!back) back=texture(width,height,nullptr,false);
        if (masks.size() < p.mask_count) masks.resize(p.mask_count);
        // Mask IDs and budgets are logical. A completed mask is the only
        // slot that can be targeted or sampled by the validated draw plan.
        for (std::size_t i = 0; i < used_masks.size(); ++i) {
            if (used_masks[i] && !masks[i].texture)
                masks[i].texture = texture(width, height, nullptr, true);
        }
        std::vector<GLuint> ids;ids.reserve(p.atlases.size());
        ++serial;
        for(const auto& atlas:p.atlases) {
            auto it=std::find_if(atlases.begin(),atlases.end(),[&](const auto& a){return a.texture.lock()==atlas;});
            if(it==atlases.end()){
                const auto& t=*atlas;
                // A driver may expand compressed textures internally. Admission
                // remains based on the full RGBA footprint on both paths.
                Atlas a{atlas, 0, psb_texture_rgba_bytes(t), serial};
                std::size_t uploaded_bytes;
                if (can_upload_bc3(t)) {
                    uploaded_bytes = t.bc3.size();
                    a.id = texture(t.width, t.height, t.bc3.data(), false, uploaded_bytes);
                } else {
                    const auto decoded = t.bc3.empty() ? std::vector<std::uint8_t>{}
                                                      : decode_psb_bc3(t.width, t.height, t.bc3);
                    const auto& pixels = t.bc3.empty() ? t.rgba : decoded;
                    uploaded_bytes = pixels.size();
                    a.id = texture(t.width, t.height, pixels.data(), false);
                }
                try{atlases.push_back(std::move(a));}catch(...){delete_texture(a.id);throw;}
                it=std::prev(atlases.end());texture_bytes+=it->bytes;
                ++counters.atlas_uploads;
                counters.atlas_upload_bytes += uploaded_bytes;
            }
            it->used=serial;ids.push_back(it->id);
        }
        glBindTexture(GL_TEXTURE_2D,0);
        return ids;
    }
    PsbGpuStats stats() const {
        auto result=counters;
        result.readback_bytes += *backing_read_bytes;
        const auto allocated_masks = std::count_if(masks.begin(), masks.end(),
            [](const MaskTarget& mask) { return mask.texture != 0; });
        const auto targets = std::size_t(color != 0 || had_color_target) + std::size_t(back != 0)
                           + std::size_t(allocated_masks);
        result.resident_bytes=texture_bytes+targets*width*height*4;
        return result;
    }
#include "psb_gles_draw.inc"

