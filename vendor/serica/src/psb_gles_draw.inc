// SPDX-License-Identifier: GPL-3.0-or-later
    void clear_index_buffers() noexcept {
        for (const auto& item : index_buffers) glDeleteBuffers(1, &item.buffer);
        index_buffers.clear();
        index_bytes = 0;
    }

    void bind_indices(psb::MeshGrid grid) {
        const auto found = std::find_if(index_buffers.begin(), index_buffers.end(),
            [grid](const auto& item) { return !(item.grid != grid); });
        if (found != index_buffers.end()) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, found->buffer);
            std::rotate(found, std::next(found), index_buffers.end());
            return;
        }
        const auto indices = grid_indices(grid);
        const auto bytes = indices.size() * sizeof(GLushort);
        while (index_buffers.size() == max_index_buffers || bytes > max_index_bytes - index_bytes) {
            const auto& victim = index_buffers.front();
            glDeleteBuffers(1, &victim.buffer);
            index_bytes -= victim.bytes;
            index_buffers.erase(index_buffers.begin());
        }
        GLuint buffer = 0;
        glGenBuffers(1, &buffer);
        if (!buffer) throw std::runtime_error("GL returned PSB index buffer zero");
        try {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, bytes, indices.data(), GL_STATIC_DRAW);
            gl_check("upload PSB mesh indices");
            index_buffers.push_back({grid, buffer, bytes});
        } catch (...) {
            glDeleteBuffers(1, &buffer);
            throw;
        }
        index_bytes += bytes;
    }


    void end_pass() {
        if(active) {const GLenum store=PsbPls::store;pls.end(1,&store);active=false;gl_check("store PSB pixel local plane");}
        bound_target=0;
    }
    void bind_target(GLuint target,const std::array<unsigned char,4>* clear_rgba,
                     bool* validated = nullptr) {
        if(target==bound_target&&!clear_rgba)return;
        end_pass();
        glBindFramebuffer(GL_FRAMEBUFFER,fbo);
        for(unsigned i=0;i<bound_clip_count;++i){glActiveTexture(GL_TEXTURE0+mask_unit(i));glBindTexture(GL_TEXTURE_2D,0);}
        bound_clip_count=0;
        glActiveTexture(GL_TEXTURE0);
        std::array<GLfloat,4> clear{};
        if(clear_rgba)for(unsigned i=0;i<4;++i)clear[i]=(*clear_rgba)[i]/255.f;
        if(use_pls){
            pls.plane(0,target,0,0);gl_check("select PSB pixel local plane");
            if(clear_rgba)pls.clear(0,clear.data());
            const GLenum load=clear_rgba?PsbPls::clear_op:PsbPls::load;
            pls.begin(1,&load);gl_check("begin PSB pixel local pass");active=true;
        }else{
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,target,0);
            if(clear_rgba){glClearColor(clear[0],clear[1],clear[2],clear[3]);glClear(GL_COLOR_BUFFER_BIT);}
        }
        // The FBO has no other mutable attachments. The exact owned texture
        // level and its qualification travel together for this EGL context.
        const bool qualify = clear_rgba && (!validated || !*validated);
        if (qualify) {
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                throw std::runtime_error("incomplete PSB GLES target");
            if (!use_pls && target == color) {
                for (GLenum channel : {GL_RED_BITS, GL_GREEN_BITS, GL_BLUE_BITS, GL_ALPHA_BITS}) {
                    GLint bits = 0;
                    glGetIntegerv(channel, &bits);
                    if (bits < 8) throw std::runtime_error("PSB GLES target requires eight bits per RGBA channel");
                }
            }
        }
        if (use_pls || qualify) gl_check("select/clear PSB GLES target");
        if (qualify && validated) *validated = true;
        bound_target = target;
    }
    void finish_bindings() noexcept {
        if(active){const GLenum store=PsbPls::store;pls.end(1,&store);active=false;}
        glBindFramebuffer(GL_FRAMEBUFFER,fbo);
        if(use_pls)pls.plane(0,0,0,0);else glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0);
        glBindFramebuffer(GL_FRAMEBUFFER,read_fbo);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0);
        glBindFramebuffer(GL_FRAMEBUFFER,0);
        for(unsigned i=0;i<bound_clip_count;++i){glActiveTexture(GL_TEXTURE0+mask_unit(i));glBindTexture(GL_TEXTURE_2D,0);}
        bound_clip_count=0;
        glActiveTexture(GL_TEXTURE2);glBindTexture(GL_TEXTURE_2D,0);glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,0);
        glDisableVertexAttribArray(0);
        if (color_attribute_used) {
            glDisableVertexAttribArray(1);
            color_attribute_used=false;
        }
        glBindBuffer(GL_ARRAY_BUFFER,0);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,0);
        bound_target=0;
    }
    std::vector<GLushort> grid_indices(psb::MeshGrid grid) const {
        std::vector<GLushort> indices;
        indices.reserve(6*grid.x*grid.y);
        const auto stride = grid.x + 1;
        for(unsigned y=0;y<grid.y;++y)for(unsigned x=0;x<grid.x;++x){
            const auto tl=static_cast<GLushort>(y*stride+x),tr=static_cast<GLushort>(tl+1);
            const auto bl=static_cast<GLushort>(tl+stride),br=static_cast<GLushort>(bl+1);
            indices.insert(indices.end(),{tl,bl,tr,tr,bl,br});
        }
        return indices;
    }
    static void append_vertices(const Mesh& mesh, std::vector<Vertex>& vertices) {
        for (const auto& v : mesh.vertices)
            vertices.push_back({GLfloat(v.x), GLfloat(v.y), GLfloat(v.u), GLfloat(v.v)});
    }
    void upload_vertices(const std::vector<Vertex>& vertices) {
        const auto bytes = vertices.size() * sizeof(Vertex);
        glBufferData(GL_ARRAY_BUFFER, bytes, vertices.data(), GL_STREAM_DRAW);
        ++counters.vertex_uploads;
        counters.vertex_upload_bytes += bytes;
    }
    bool upload_plan_vertices(const Plan& plan) {
        if (plan.ops.empty()) return false;
        // Large plans keep the original per-mesh path rather than growing a
        // second full copy of their geometry. Each index stays mesh-local.
        constexpr std::size_t max_vertices = (8u * 1024 * 1024) / sizeof(Vertex);
        constexpr auto unused = std::numeric_limits<std::size_t>::max();
        vertex_offsets.assign(plan.meshes.size(), unused);
        std::size_t count = 0;
        for (const auto& op : plan.ops) {
            if (op.kind != Op::Kind::draw_mask && op.kind != Op::Kind::draw_color) continue;
            auto& offset = vertex_offsets[op.mesh];
            if (offset != unused) continue;
            const auto size = plan.meshes[op.mesh].vertices.size();
            if (size > max_vertices - count) return false;
            offset = count;
            count += size;
        }
        if (!count) return false;
        packed_vertices.clear();
        packed_vertices.reserve(count);
        for (std::size_t i = 0; i < plan.meshes.size(); ++i) {
            if (vertex_offsets[i] == unused) continue;
            vertex_offsets[i] = packed_vertices.size();
            append_vertices(plan.meshes[i], packed_vertices);
        }
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        upload_vertices(packed_vertices);
        gl_check("upload PSB frame vertices");
        return true;
    }
    struct Bounds {
        GLfloat left, top, right, bottom;
        explicit Bounds(const Vertex& v) : left(v.x), top(v.y), right(v.x), bottom(v.y) {}
        void include(const Vertex& v) {
            left = std::min(left, v.x); right = std::max(right, v.x);
            top = std::min(top, v.y); bottom = std::max(bottom, v.y);
        }
    };
    struct BackdropRect {
        int left, top, right, bottom;
        bool empty() const { return left >= right || top >= bottom; }
    };
    // GL clip/interpolation may round an edge subpixel differently from the
    // double-precision planner. Include a one-pixel halo in captured bounds.
    BackdropRect backdrop_rect(const Bounds& b) const {
        const auto bound=[](double n,unsigned limit){return static_cast<int>(std::clamp(n,0.,double(limit)));};
        return {bound(std::floor(b.left)-1.,width), bound(std::floor(b.top)-1.,height),
                bound(std::ceil(b.right)+1.,width), bound(std::ceil(b.bottom)+1.,height)};
    }
    void draw_with_backdrop(BackdropRect rect, std::size_t first, GLsizei count) {
        if (rect.empty()) return;
        if (!framebuffer_fetch) {
            const auto y = static_cast<GLint>(height) - rect.bottom;
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, rect.left, y, rect.left, y,
                                rect.right - rect.left, rect.bottom - rect.top);
        }
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT,
                       reinterpret_cast<const void*>(first * sizeof(GLushort)));
        ++counters.draws;
        counters.triangles += unsigned(count) / 3;
    }
    // Allow projection and raster-coordinate rounding for an unclipped patch
    // on a highp device. A sign of zero requires a smaller group or a new copy.
    static constexpr double backdrop_guard = 0.125;
    static int guarded_turn(const Vertex& a, const Vertex& b, const Vertex& c) {
        const double x = double(b.x)-a.x, y = double(b.y)-a.y;
        const double u = double(c.x)-a.x, v = double(c.y)-a.y;
        const double det = x*v - y*u, e = 2*backdrop_guard;
        const double error = e * (std::abs(x)+std::abs(y)+std::abs(u)+std::abs(v)+2*e);
        return (det > error) - (det < -error);
    }
    static bool separated_edges(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d) {
        const auto apart = [](double p, double q, double r, double s) {
            return std::max(p,q)+2*backdrop_guard < std::min(r,s) ||
                   std::max(r,s)+2*backdrop_guard < std::min(p,q);
        };
        if (apart(a.x,b.x,c.x,d.x) || apart(a.y,b.y,c.y,d.y)) return true;
        const int c_side = guarded_turn(a,b,c), d_side = guarded_turn(a,b,d);
        if (c_side && c_side == d_side) return true;
        const int a_side = guarded_turn(c,d,a), b_side = guarded_turn(c,d,b);
        return a_side && a_side == b_side;
    }
    struct GridPatch { unsigned x0, y0, x1, y1; };
    // Uniform triangle winding and a simple outer boundary imply no interior
    // overlap: internal edges cancel, so the triangle winding sum is at most
    // one in magnitude. GLES rasterizes the shared edges only once.
    static bool unfolded_patch(const Vertex* vertices, unsigned stride, GridPatch patch) {
        const auto at = [&](unsigned x, unsigned y) -> const Vertex& { return vertices[y*stride+x]; };
        const auto [x0,y0,x1,y1] = patch;
        const int winding = guarded_turn(at(x0,y0), at(x0,y0+1), at(x0+1,y0));
        if (!winding) return false;
        for (unsigned y=y0; y<y1; ++y)
            for (unsigned x=x0; x<x1; ++x)
                if (guarded_turn(at(x,y),at(x,y+1),at(x+1,y)) != winding ||
                    guarded_turn(at(x+1,y),at(x,y+1),at(x+1,y+1)) != winding)
                    return false;
        if (x1-x0 == 1 && y1-y0 == 1) return true; // Two triangles on opposite sides of their diagonal.

        // validate() limits the grid to 64 cells per side.
        std::array<const Vertex*, 4*64> boundary;
        std::size_t n = 0;
        for (unsigned x=x0; x<x1; ++x) boundary[n++] = &at(x,y0);
        for (unsigned y=y0; y<y1; ++y) boundary[n++] = &at(x1,y);
        for (unsigned x=x1; x>x0; --x) boundary[n++] = &at(x,y1);
        for (unsigned y=y1; y>y0; --y) boundary[n++] = &at(x0,y);
        const auto monotone = [](double a, double b, double c) {
            const auto e = 2*backdrop_guard;
            return (a+e<b && b+e<c) || (a>b+e && b>c+e);
        };
        for (std::size_t i=0; i<n; ++i) {
            const auto& a = *boundary[i];
            const auto& b = *boundary[(i+1)%n];
            const auto& c = *boundary[(i+2)%n];
            if (!monotone(a.x,b.x,c.x) && !monotone(a.y,b.y,c.y) && !guarded_turn(a,b,c))
                return false; // Edges meeting at b must not double back.
            for (std::size_t j=i+2; j<n && !(i==0 && j==n-1); ++j)
                if (!separated_edges(a,b,*boundary[j],*boundary[(j+1)%n])) return false;
        }
        return true;
    }
    void draw_backdrop_cell(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d,
                            std::size_t first) {
        Bounds first_triangle(a); first_triangle.include(d); first_triangle.include(b);
        draw_with_backdrop(backdrop_rect(first_triangle), first, 3);
        Bounds second_triangle(b); second_triangle.include(d); second_triangle.include(c);
        draw_with_backdrop(backdrop_rect(second_triangle), first+3, 3);
    }
    void draw_backdrop_patch(const Vertex* vertices, unsigned divisions, GridPatch patch) {
        const auto at = [&](unsigned x, unsigned y) -> const Vertex& { return vertices[y*(divisions+1)+x]; };
        const auto [x0,y0,x1,y1] = patch;
        Bounds bounds(at(x0,y0));
        for (unsigned y=y0; y<=y1; ++y)
            for (unsigned x=x0; x<=x1; ++x) bounds.include(at(x,y));
        const auto rect = backdrop_rect(bounds);
        if (rect.empty()) return;
        const auto first = std::size_t(6) * (y0*divisions+x0);
        // Intersecting an unfolded patch with the viewport preserves its
        // non-overlapping coverage. Keep the highp projection and clipping
        // within the coordinate range used by the subpixel proof.
        constexpr double projection_limit = 8192;
        if (bounds.left >= -projection_limit && bounds.top >= -projection_limit &&
            bounds.right <= projection_limit && bounds.bottom <= projection_limit &&
            unfolded_patch(vertices, divisions+1, patch)) {
            draw_with_backdrop(rect, first, GLsizei(6*(x1-x0)*(y1-y0)));
        } else if (y1-y0 > 1) {
            const auto mid = y0+(y1-y0)/2;
            draw_backdrop_patch(vertices, divisions, {x0,y0,x1,mid});
            draw_backdrop_patch(vertices, divisions, {x0,mid,x1,y1});
        } else if (x1-x0 > 1) {
            // Split columns only in a single row. All runs are contiguous
            // in the original index buffer, even when patches overlap.
            const auto mid = x0+(x1-x0)/2;
            draw_backdrop_patch(vertices, divisions, {x0,y0,mid,y1});
            draw_backdrop_patch(vertices, divisions, {mid,y0,x1,y1});
        } else {
            draw_backdrop_cell(at(x0,y0),at(x1,y0),at(x1,y1),at(x0,y1),first);
        }
    }
    void capture_spatial(const psb::SpatialPass& pass, bool mosaic) {
        end_pass();
        glBindFramebuffer(GL_FRAMEBUFFER, read_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, back);
        const auto bottom = height - pass.bottom;
        const auto w = pass.right - pass.left, h = pass.bottom - pass.top;
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, pass.left, bottom, pass.left, bottom, w, h);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mosaic ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mosaic ? GL_NEAREST : GL_LINEAR);
        glUniform4f(u.capture, GLfloat(pass.left), GLfloat(bottom), GLfloat(w), GLfloat(h));
        if (mosaic) {
            if (const auto& corner = pass.mosaic_corner) {
                glUniform4f(u.mosaic, pass.mosaic_cell, GLfloat((*corner)[0]), GLfloat((*corner)[1]), 1.f);
            } else {
                glUniform4f(u.mosaic, pass.mosaic_cell, pass.mosaic_phase[0], pass.mosaic_phase[1], 0.f);
            }
        } else {
            const auto& kernel = psb::blur_kernel(pass.blur_kernel);
            glUniform2f(u.blur_axis, pass.vertical ? 0.f : 1.f, pass.vertical ? 1.f : 0.f);
            glUniform3fv(u.blur_offsets, 1, kernel.offsets.data());
            glUniform4fv(u.blur_weights, 1, kernel.weights.data());
        }
        bind_target(color, nullptr);
        glScissor(pass.left, bottom, w, h);
        glEnable(GL_SCISSOR_TEST);
    }
    void mesh_draw(const Plan& p, std::size_t mesh_index, const std::vector<GLuint>& textures,
                   bool mask_draw, bool packed) {
        const auto& m = p.meshes[mesh_index];
        const bool spatial = !mask_draw && psb::spatial_mode(m.blend_mode);
        if (spatial && m.spatial_passes.empty()) return;
        const bool gradient=!m.vertex_colors.empty();
        if (gradient_active!=gradient) select_material(p,gradient);
        const auto& tex=*p.atlases[m.atlas];
        glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,textures[m.atlas]);
        const bool compressed_atlas = can_upload_bc3(tex);
        // The RGBA shader samples exact texel centers and performs its own
        // interpolation. Only the compressed path needs hardware filtering.
        const GLint filter = p.smoothing && compressed_atlas ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filter);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,filter);
        glUniform4f(u.tile,GLfloat(m.left),GLfloat(m.top),GLfloat(m.width),GLfloat(m.height));
        glUniform2f(u.atlas_size,GLfloat(tex.width),GLfloat(tex.height));
        glUniform1i(u.compressed_atlas, compressed_atlas);
        glUniform4f(u.gain,GLfloat(m.gain[0]),GLfloat(m.gain[1]),GLfloat(m.gain[2]),GLfloat(m.gain[3]));
        glUniform1f(u.gray,GLfloat(m.grayscale));glUniform1f(u.opacity,GLfloat(m.opacity));
        glUniform1i(u.op,GLint(m.blend_mode));glUniform1i(u.mask,mask_draw);glUniform1i(u.clip_count,GLint(m.clips.size()));
        const auto bind_clips = [&] {
            for(unsigned i=0;i<m.clips.size();++i){
                glActiveTexture(GL_TEXTURE0+mask_unit(i));glBindTexture(GL_TEXTURE_2D,masks.at(m.clips[i]).texture);
            }
            bound_clip_count=std::max<unsigned>(bound_clip_count,static_cast<unsigned>(m.clips.size()));
        };
        const auto offset = packed ? vertex_offsets[mesh_index] : 0;
        std::vector<Vertex> immediate;
        const Vertex* vertices;
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        if (packed) {
            vertices = packed_vertices.data() + offset;
        } else {
            immediate.reserve(m.vertices.size());
            append_vertices(m, immediate);
            vertices = immediate.data();
            upload_vertices(immediate);
        }
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<const void*>(offset * sizeof(Vertex)));
        if (gradient) {
            static_assert(sizeof(m.vertex_colors[0]) == 4);
            const auto bytes=m.vertex_colors.size()*sizeof(m.vertex_colors[0]);
            glBindBuffer(GL_ARRAY_BUFFER,color_buffer);
            glBufferData(GL_ARRAY_BUFFER,bytes,m.vertex_colors.data(),GL_STREAM_DRAW);
            // Interpolate the exact integers, then normalize in the fragment.
            glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,GL_FALSE,0,nullptr);
            glEnableVertexAttribArray(1);
            color_attribute_used=true;
            ++counters.vertex_uploads;
            counters.vertex_upload_bytes+=bytes;
        }
        bind_indices(m.grid);
        const GLsizei n=GLsizei(6*m.grid.x*m.grid.y);
        if (spatial) {
            for (const auto& pass : m.spatial_passes) {
                capture_spatial(pass, m.blend_mode == psb::mosaic_mode);
                bind_clips();
                glDrawElements(GL_TRIANGLES,n,GL_UNSIGNED_SHORT,nullptr);
                glDisable(GL_SCISSOR_TEST);
                ++counters.draws;
            }
            counters.triangles += (unsigned(n)/3u)*m.spatial_passes.size();
#ifndef NDEBUG
            if (use_pls) gl_check("draw PSB GLES spatial mesh");
#endif
            return;
        }
        bind_clips();
        if(use_pls){
            glDrawElements(GL_TRIANGLES,n,GL_UNSIGNED_SHORT,nullptr);++counters.draws;
            counters.triangles += unsigned(n) / 3;
        }else{
            if (!framebuffer_fetch) {
                glActiveTexture(GL_TEXTURE2);glBindTexture(GL_TEXTURE_2D,back);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            }
            if (batch_backdrop && width <= 8192 && height <= 8192) {
                draw_backdrop_patch(vertices, m.grid.x, {0,0,m.grid.x,m.grid.y});
            } else {
                const auto stride = m.grid.x+1;
                for (unsigned y=0; y<m.grid.y; ++y)
                    for (unsigned x=0; x<m.grid.x; ++x) {
                        const auto a = y*stride+x;
                        draw_backdrop_cell(vertices[a],vertices[a+1],vertices[a+stride+1],vertices[a+stride],
                                           std::size_t(6)*(y*m.grid.x+x));
                    }
            }
        }
#ifndef NDEBUG
        if (use_pls) gl_check("draw PSB GLES mesh");
#endif
    }
    void read(MutableRgbaPixels dst) {
        end_pass();
        if(use_pls)pls.plane(0,0,0,0);
        glBindFramebuffer(GL_FRAMEBUFFER,read_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color,0);
        if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)throw std::runtime_error("incomplete PSB readback FBO");
        const auto stride=std::size_t(width)*4,bytes=stride*height;
        if(read_buffer.size()!=bytes)read_buffer.resize(bytes);
        glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,read_buffer.data());
        gl_check("draw/read PSB straight RGBA8 frame");
        counters.readback_bytes += bytes;
        for(unsigned y=0;y<height;++y)std::memcpy(dst.data+y*dst.row_bytes,read_buffer.data()+(height-1-y)*stride,stride);
    }
    // Verify the linked shader on an actual RGBA8 attachment. Some drivers
    // advertise coherent ES2 fetch and accept the program but return blank
    // pixels. Use two source-over draws so a stale destination also fails.
    bool verify_framebuffer_fetch() {
        const PsbCurrentTarget caller(clip_slots+2);
        // Probe resources have never been published. Clear them on both
        // outcomes before restoring the borrowed state.
        struct ProbeResources {
            PsbGlesDevice& device;
            ~ProbeResources() {
                for (auto& atlas : device.atlases) delete_texture(atlas.id);
                device.atlases.clear();
                device.release_color();
                delete_texture(device.back);
                device.clear_index_buffers();
                device.width = device.height = 0;
                device.had_color_target = false;
                device.texture_bytes = device.serial = 0;
                device.counters = {};
            }
        } resources{*this};
        Plan probe;
        probe.model=std::make_shared<PsbModel>();
        probe.width=probe.height=2;
        probe.clear={0,0,0,255};
        auto atlas=std::make_shared<PsbTexture>();
        atlas->width=atlas->height=atlas->truncated_width=atlas->truncated_height=1;
        atlas->rgba={255,64,0,128};
        probe.atlases.push_back(atlas);
        Mesh mesh;
        mesh.width=mesh.height=1;
        mesh.grid={1,1};
        mesh.gain={1,1,1,1};
        mesh.opacity=1;
        mesh.vertices={{0,0,0,0},{2,0,1,0},{0,2,0,1},{2,2,1,1}};
        probe.meshes.push_back(std::move(mesh));
        probe.ops.assign(2,{Op::Kind::draw_color,0,0});
        std::array<unsigned char,16> rgba{};
        render(probe,{rgba.data(),rgba.size(),8,2,2},{});
        const std::array<unsigned char,4> expected{192,48,0,255};
        bool valid=true;
        for (unsigned i=0;i<rgba.size();i+=4)
            valid=valid && std::equal(expected.begin(),expected.end(),rgba.begin()+i);

        return valid;
    }
    void select_material(const Plan& plan, bool gradient) {
        if (gradient && !gradient_program) {
            const GLuint shader=link_mesh_program(framebuffer_fetch,true);
            GLuint buffer=0;
            try {
                gradient_material=uniform_locations(shader);
                glGenBuffers(1,&buffer);
                gl_check("prepare PSB gradient material");
                if (!buffer) throw std::runtime_error("missing PSB gradient color buffer");
            } catch (...) {
                if (buffer) glDeleteBuffers(1,&buffer);
                glDeleteProgram(shader);
                throw;
            }
            gradient_program=shader;
            color_buffer=buffer;
        }
        glUseProgram(gradient ? gradient_program : program);
        if (!gradient && color_attribute_used) {
            glDisableVertexAttribArray(1);
            color_attribute_used=false;
        }
        if (gradient || gradient_active) u=gradient ? gradient_material : uniform_material;
        gradient_active=gradient;
        glUniform2f(u.canvas, GLfloat(width), GLfloat(height));
        glUniform1i(u.smoothing, plan.smoothing);
    }
    void configure_draw(const Plan& plan) {
        select_material(plan,false);
        glViewport(0, 0, width, height);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        for (const auto flag : PsbCurrentTarget::flags) glDisable(flag);
    }
    void draw_plan(const Plan& plan, const std::vector<GLuint>& textures, bool packed) {
        const std::array<unsigned char, 4> zero{};
        for (const auto& op : plan.ops) {
            switch (op.kind) {
            case Op::Kind::clear_mask: {
                auto& mask = masks.at(op.mask);
                bind_target(mask.texture, &zero, &mask.validated);
                break;
            }
            case Op::Kind::end_mask:
                end_pass();
                break;
            case Op::Kind::draw_mask:
                bind_target(masks.at(op.mask).texture, nullptr);
                mesh_draw(plan, op.mesh, textures, true, packed);
                break;
            case Op::Kind::draw_color:
                bind_target(color, nullptr);
                mesh_draw(plan, op.mesh, textures, false, packed);
                break;
            }
        }
    }
    void render(const Plan& p,MutableRgbaPixels dst,const RenderLimits& limits) {
        require_owner();const auto start=std::chrono::steady_clock::now();
        const auto used_masks = validate(p,dst,limits);
        CurrentScope current(display);current.bind(surface,context);
        try{
            glActiveTexture(GL_TEXTURE0);glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_PACK_ALIGNMENT,1);
            const bool reuse=color && width==p.width && height==p.height;
            const auto textures=prepare_textures(p,limits,used_masks);
            if(reuse)++counters.framebuffer_reuses;
            const bool packed = upload_plan_vertices(p);
            const auto prepared=std::chrono::steady_clock::now();
            configure_draw(p);
            bind_target(color, &p.clear, &color_validated);
            draw_plan(p, textures, packed);
            const auto drawn=std::chrono::steady_clock::now();
            read(dst);finish_bindings();gl_check("finish PSB GLES frame");
            const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
            counters.last_prepare_ms=ms(start,prepared);counters.last_draw_ms=ms(prepared,drawn);
            counters.last_readback_ms=ms(drawn,std::chrono::steady_clock::now());
        }catch(...){finish_bindings();throw;}
        current.finish();
        ++counters.frames;
    }
    std::optional<RgbaImage> render_image(const Plan& p,const RenderLimits& limits) {
        if(!output_targets)return std::nullopt;
        require_owner();const auto start=std::chrono::steady_clock::now();
        const auto row_bytes=std::size_t(p.width)*4,total_bytes=row_bytes*p.height;
        unsigned char dummy=0;
        const auto used_masks = validate(p,{&dummy,total_bytes,row_bytes,p.width,p.height},limits);
        CurrentScope current(display);current.bind(surface,context);
        std::shared_ptr<const GpuRgbaBacking> backing;
        try{
            glActiveTexture(GL_TEXTURE0);glPixelStorei(GL_UNPACK_ALIGNMENT,1);glPixelStorei(GL_PACK_ALIGNMENT,1);
            const bool reuse=(color || had_color_target) && width==p.width && height==p.height;
            const auto textures=prepare_textures(p,limits,used_masks);
            if(reuse)++counters.framebuffer_reuses;
            const bool packed = upload_plan_vertices(p);
            const auto prepared=std::chrono::steady_clock::now();
            configure_draw(p);
            bind_target(color, &p.clear, &color_validated);
            draw_plan(p, textures, packed);
            const auto drawn=std::chrono::steady_clock::now();
            finish_bindings();gl_check("finish PSB GLES frame");
            const GLuint rendered=color;color=0;had_color_target=true;
            const auto validated = std::exchange(color_validated, false);
            backing=output_targets->adopt(rendered,width,height,use_pls,validated,backing_read_bytes);
            if (!backing) throw std::runtime_error("PSB GLES output pool returned an empty backing");
            const auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
            counters.last_prepare_ms=ms(start,prepared);counters.last_draw_ms=ms(prepared,drawn);
            counters.last_readback_ms=0;
        }catch(...){finish_bindings();throw;}
        current.finish();
        ++counters.frames;
        return RgbaImage{p.width,p.height,RgbaPixels(std::move(backing),total_bytes)};
    }

    void ensure_copy_program() {
        if (copy_program) return;
        Shader vs(GL_VERTEX_SHADER, R"(
attribute vec2 position;
varying highp vec2 uv;
void main() { gl_Position=vec4(position,0.0,1.0); uv=0.5*position+0.5; }
)");
        Shader fs(GL_FRAGMENT_SHADER, R"(
precision highp float;
varying highp vec2 uv;
uniform highp sampler2D image;
void main() { gl_FragColor=texture2D(image,uv); }
)");
        const auto name = glCreateProgram();
        try {
            gl_check("create PSB current target copy program");
            if (!name) throw std::runtime_error("GL returned PSB copy program zero");
            glAttachShader(name, vs.name);
            glAttachShader(name, fs.name);
            glBindAttribLocation(name, 0, "position");
            glLinkProgram(name);
            gl_check("link PSB current target copy program");
            GLint linked = 0;
            glGetProgramiv(name, GL_LINK_STATUS, &linked);
            if (!linked) throw std::runtime_error("PSB current target copy program failed to link");
        } catch (...) {
            if (name) glDeleteProgram(name);
            throw;
        }
        copy_program = name;
    }

    void render_current(const std::shared_ptr<const PsbModel>& model, const psb::Pose& pose,
                        const RenderLimits& limits) {
        require_owner();
        if (eglGetCurrentDisplay() != display || eglGetCurrentContext() != context ||
            eglGetCurrentSurface(EGL_DRAW) != eglGetCurrentSurface(EGL_READ))
            throw std::logic_error("PSB render requires its GLES context and a current color target");
        const auto start = std::chrono::steady_clock::now();
        GLint viewport[4]{};
        glGetIntegerv(GL_VIEWPORT, viewport);
        if (viewport[2] == 0 || viewport[3] == 0) return;
        const auto width = static_cast<unsigned>(viewport[2]), height = static_cast<unsigned>(viewport[3]);
        const auto plan = psb::prepare_gpu_frame(model, pose, width, height);
        if (plan.ops.empty()) return;
        unsigned char dummy = 0;
        const auto row = std::size_t(width) * 4;
        const auto used_masks = validate(plan, {&dummy, row * height, row, width, height}, limits);
        unsigned used_units = 3;
        for (const auto& mesh : plan.meshes)
            if (mesh.clips.size() > 1) used_units = std::max(used_units, 2u + static_cast<unsigned>(mesh.clips.size()));
        const bool uses_colors=std::any_of(plan.meshes.begin(),plan.meshes.end(),
            [](const Mesh& mesh){return !mesh.vertex_colors.empty();});
        const PsbCurrentTarget caller(used_units,uses_colors);
        GLint limit = std::numeric_limits<GLint>::max();
        EGLint target_w = limit, target_h = limit;
        if (!caller.framebuffer &&
            (!eglQuerySurface(display, eglGetCurrentSurface(EGL_DRAW), EGL_WIDTH, &target_w) ||
             !eglQuerySurface(display, eglGetCurrentSurface(EGL_DRAW), EGL_HEIGHT, &target_h)))
            egl_error("query current PSB color target");
        const PixelRect area{viewport[0], viewport[1], viewport[2], viewport[3]};
        const auto drawable = intersect_pixels(area, {0, 0, target_w, target_h});
        auto clip = drawable;
        if (glIsEnabled(GL_SCISSOR_TEST))
            clip = intersect_pixels(clip, {caller.scissor[0], caller.scissor[1], caller.scissor[2], caller.scissor[3]});
        if (!clip.width || !clip.height) return;
        glBindFramebuffer(GL_FRAMEBUFFER, caller.framebuffer);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("incomplete current PSB color target");
        GLint samples = 0;
        glGetIntegerv(GL_SAMPLE_BUFFERS, &samples);
        if (samples)
            throw std::logic_error("PSB current target requires a single-sample color attachment");

        try {
            ensure_copy_program();
            glActiveTexture(GL_TEXTURE0);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            const auto textures = prepare_textures(plan, limits, used_masks);
            const bool packed = upload_plan_vertices(plan);
            const auto prepared = std::chrono::steady_clock::now();
            const bool spatial = has_spatial(plan);
            if (spatial || !color_validated) {
                // Destination samples can cross the caller's output scissor.
                // A new scratch attachment also needs its first validation.
                configure_draw(plan);
                const std::array<unsigned char,4> zero{};
                bind_target(color, &zero, &color_validated);
                end_pass();
            }
            const auto read_area = spatial ? drawable : clip;
            // Each primitive blends against the current color contents. Use a
            // GPU copy to seed the same RGBA8 path used by Surface rendering.
            glBindFramebuffer(GL_FRAMEBUFFER, caller.framebuffer);
            glBindTexture(GL_TEXTURE_2D, color);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, read_area.x - area.x, read_area.y - area.y,
                                read_area.x, read_area.y, read_area.width, read_area.height);
            gl_check("copy current PSB color target to scratch");
            configure_draw(plan);
            draw_plan(plan, textures, packed);
            finish_bindings();
            // Both rendering paths must check the scratch draw before any
            // writes to the caller's target.
            gl_check("finish PSB scratch frame");

            glBindFramebuffer(GL_FRAMEBUFFER, caller.framebuffer);
            glViewport(area.x, area.y, area.width, area.height);
            glEnable(GL_SCISSOR_TEST);
            glScissor(clip.x, clip.y, clip.width, clip.height);
            glColorMask(caller.color_mask[0], caller.color_mask[1], caller.color_mask[2], caller.color_mask[3]);
            glUseProgram(copy_program);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, color);
            constexpr GLfloat triangle[] = {-1, -1, 3, -1, -1, 3};
            glBindBuffer(GL_ARRAY_BUFFER, vbo);
            glBufferData(GL_ARRAY_BUFFER, sizeof(triangle), triangle, GL_STREAM_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            gl_check("submit PSB to current color target");
            const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b-a).count(); };
            counters.last_prepare_ms = ms(start, prepared);
            counters.last_draw_ms = ms(prepared, std::chrono::steady_clock::now());
            counters.last_readback_ms = 0;
            ++counters.frames;
        } catch (...) {
            finish_bindings();
            throw;
        }
    }
};

class PsbGlesFrameService final:public PsbFrameRenderer {
public:
    using DeviceSlot = std::weak_ptr<PsbGlesDevice>;
private:
    std::shared_ptr<DeviceSlot> device_;
    RenderLimits limits_;
    std::shared_ptr<PsbGlesDevice> device() const {
        auto d=device_->lock();if(!d)throw std::logic_error("PSB GLES renderer has retired");
        d->require_owner();return d;
    }
public:
    PsbGlesFrameService(const std::shared_ptr<PsbGlesDevice>& device,RenderLimits limits)
        : PsbGlesFrameService(std::make_shared<DeviceSlot>(device),limits) {}
    PsbGlesFrameService(std::shared_ptr<DeviceSlot> device,RenderLimits limits)
        : device_(std::move(device)),limits_(limits) {}
    bool accepts_bc3_atlases() const noexcept override { return true; }
    bool supports_current_target() const noexcept override { return true; }
    void render(const psb::GpuFramePlan& p,MutableRgbaPixels out) override {device()->render(p,out,limits_);}
    std::optional<RgbaImage> render_image(const psb::GpuFramePlan& p) override {return device()->render_image(p,limits_);}
    void render_current(const std::shared_ptr<const PsbModel>& model, const psb::Pose& pose) override {
        device()->render_current(model, pose, limits_);
    }
    PsbGpuStats stats() const override {return device()->stats();}
};
