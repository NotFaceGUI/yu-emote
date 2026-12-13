// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_grid_cache.hpp"
#include "psb_frame_signature.hpp"
#include "psb_compositor.hpp"
#include "psb_blend.hpp"
#include "psb_mesh_combinator.hpp"
#include "psb_spatial.hpp"
#include <cfloat>
#include <charconv>
#include <deque>
#include <functional>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#if defined(__x86_64__) && defined(__GNUC__) && !defined(_MSC_VER) \
        && !defined(__FAST_MATH__) && !defined(__FMA__) && !defined(__FMA4__)
// Independently compiled scalar and prepared loops must use the same primitive operations.
#define SERICA_PSB_X64_ROW_RASTER 1
#include <cfenv>
#include <exception>
#include <new>
#include <system_error>
#include <thread>
#include <xmmintrin.h>
#endif

namespace serica::psb {
namespace {
using Kind = PsbValue::Kind;
[[noreturn]] void unsupported(const char* what) {
    throw PsbError(PsbErrorCode::unsupported, what);
}
double number(const PsbValue* value, double fallback = 0) {
    if (!value || value->kind == Kind::null)
        return fallback;
    if (value->kind == Kind::integer)
        return static_cast<double>(value->integer);
    if (value->kind == Kind::real && std::isfinite(value->real))
        return value->real;
    throw PsbError(PsbErrorCode::invalid, "invalid E-mote numeric frame field");
}
std::string_view string_field(const PsbValue& node, const char* field) {
    const auto* v = node.find(field);
    return v && v->kind == Kind::string ? std::string_view(v->string) : std::string_view{};
}
bool bool_field(const PsbValue* value, bool fallback = false) {
    if (!value || value->kind == Kind::null)
        return fallback;
    return value->kind == Kind::boolean ? value->boolean : number(value) != 0;
}
struct MotionRef {
    const PsbModel* archive = nullptr;
    const PsbValue* value = nullptr;
};
MotionRef find_motion(const PsbModel& model, const PsbModel* owner,
                      std::string_view chara, std::string_view name) {
    const auto lookup = [&](const PsbModel& archive) -> const PsbValue* {
        const auto* actor = archive.object.find(chara);
        const auto* motions = actor ? actor->find("motion") : nullptr;
        return motions ? motions->find(name) : nullptr;
    };
    if (model.archives.empty()) return {&model, lookup(model)};
    if (owner)
        if (const auto* hit = lookup(*owner)) return {owner, hit};
    for (const auto& archive : model.archives)
        if (archive.get() != owner)
            if (const auto* hit = lookup(*archive)) return {archive.get(), hit};
    return {};
}
struct IconRef {
    const PsbTexture* texture = nullptr;
    const PsbIcon* icon = nullptr;
};
IconRef find_icon(const PsbModel& model, const PsbModel& owner,
                  std::string_view source, std::string_view icon) {
    const auto lookup = [&](const PsbModel& archive) -> IconRef {
        if (archive.source_icon_renames.kind != Kind::null) {
            const std::string key = std::string(source) + "/" + std::string(icon);
            if (const auto* rename = archive.source_icon_renames.find(key)) {
                if (rename->kind != Kind::array || rename->array.size() < 2 ||
                    rename->array[0].kind != Kind::string || rename->array[1].kind != Kind::string)
                    throw PsbError(PsbErrorCode::invalid, "invalid E-mote icon rename pair");
                source = rename->array[0].string;
                icon = rename->array[1].string;
            }
        }
        const auto atlas = archive.sources.find(source);
        if (atlas == archive.sources.end()) return {};
        const auto hit = atlas->second.icons.find(icon);
        if (hit != atlas->second.icons.end()) return {&atlas->second.texture, &hit->second};
        return {};
    };
    if (const auto local = lookup(owner); local.icon) return local;
    // FindSourceIcon keeps the remapped pair when the owning archive misses.
    if (model.archives.empty()) return lookup(owner);
    for (const auto& archive : model.archives)
        if (const auto hit = lookup(*archive); hit.icon) return hit;
    return {};
}
double component(const PsbValue* array, std::size_t index, double fallback = 0) {
    return array && index < array->array.size() ? number(&array->array[index]) : fallback;
}
double lerp(double a, double b, double t) {
    return a + (b - a) * t;
}
struct Point {
    double x = 0, y = 0;
};
struct MeshSync;
struct LayerChannels {
    double angle=0, scale_x=1, scale_y=1, slant_x=0, slant_y=0;
    bool flip_x=false, flip_y=false;
};
struct Transform {
    double a = 1, b = 0, c = 0, d = 1, x = 0, y = 0, z = 0, opacity = 1;
    bool xz = false, xz_ancestry = false;
    const MeshSync* sync = nullptr;
    LayerChannels channels{};
    Point point(double u, double v) const {
        return {x + a * u + c * v, y + b * u + d * v};
    }
};
struct Sample {
    const PsbValue *a = nullptr, *b = nullptr;
    double fraction = 0;
};
struct FrameFields {
    const PsbValue& source;
    std::uint32_t mask;
    explicit FrameFields(const PsbValue& value) : source(value) {
        const auto* field=value.find("mask");
        mask=field && field->kind==Kind::integer ? static_cast<std::uint32_t>(field->integer) : UINT32_MAX;
    }
    const PsbValue* get(std::uint32_t bits, std::string_view key) const {
        return mask & bits ? source.find(key) : nullptr;
    }
};
double parameter_frame(const PsbValue& owner, const PsbValue& motion, const Pose& pose, double frame) {
    const auto* p = owner.find("parameterize");
    if (p && p->kind != Kind::null) {
        const auto* parameters = motion.find("parameter");
        if (!parameters || p->kind != Kind::integer || p->integer < 0 ||
            static_cast<std::uint64_t>(p->integer) >= parameters->array.size())
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote layer parameter index");
        const auto& par = parameters->array[static_cast<std::size_t>(p->integer)];
        if (!bool_field(par.find("enabled"), true)) return frame;
        const float start = static_cast<float>(number(par.find("rangeBegin")));
        const float end = static_cast<float>(number(par.find("rangeEnd")));
        const auto v = pose.variables.find(string_field(par, "id"));
        float value = v == pose.variables.end() ? 0.f : v->second;
        const float divisions = static_cast<float>(number(par.find("division")));
        if (!std::isfinite(value) || !std::isfinite(start) || !std::isfinite(end) ||
            !std::isfinite(divisions))
            throw PsbError(PsbErrorCode::invalid, "non-finite E-mote motion parameter");
        // SetVariableValue truncates a discretized input before clamping and
        // maps it to key time with separate binary32 multiply and divide.
        if (bool_field(par.find("discretization"))) value = std::trunc(value);
        value = std::clamp(value, std::min(start, end), std::max(start, end));
        return end == start || divisions <= 0 ? 0.f : (divisions * (value - start)) / (end - start);
    }
    return frame;
}
Sample select_frame(const PsbValue& layer, const PsbValue& motion, const Pose& pose, double frame,
                    float* evaluated_fraction = nullptr) {
    frame = parameter_frame(layer, motion, pose, frame);
    const auto* list = layer.find("frameList");
    if (!list || list->array.empty())
        return {};
    const auto& frames = list->array;
    const auto next =
        std::upper_bound(frames.begin(), frames.end(), frame,
                         [](double time, const PsbValue& f) { return time < number(f.find("time")); });
    if (next == frames.begin())
        return {};
    const auto& key = *std::prev(next);
    const auto* a = key.find("content");
    if (!a || a->kind == Kind::null)
        return {};
    if (next == frames.end() || number(key.find("type")) != 3)
        return {a, a, 0};
    const auto* b = next->find("content");
    const double start = number(key.find("time")), end = number(next->find("time"));
    if (!b || b->kind == Kind::null || end <= start)
        return {a, a, 0};
    if (evaluated_fraction) {
        const auto from = static_cast<float>(start), to = static_cast<float>(end);
        if (to > from)
            *evaluated_fraction = (static_cast<float>(frame) - from) / (to - from);
    }
    return {a, b, std::clamp((frame - start) / (end - start), 0., 1.)};
}

template<class MotionVisitor, class LayerVisitor>
void visit_pose_layers(const PsbModel& model, const Pose& pose, MotionVisitor motion, LayerVisitor layer) {
    unsigned visited = 0;
    const auto visit_motion = [&](const auto& enter, MotionRef ref, double time, unsigned depth) -> void {
        const auto* definition = ref.value;
        if (!definition) return;
        motion(*definition);
        const auto frame = parameter_frame(*definition, *definition, pose, time);
        const auto visit_layer = [&](const auto& visit, const PsbValue& node, unsigned level) -> void {
            if (level > 96 || ++visited > 65536)
                throw PsbError(PsbErrorCode::limit, "E-mote motion expansion limit");
            float fraction = 0;
            const auto sample = select_frame(node, *definition, pose, frame, &fraction);
            layer(node, sample, fraction);
            if (sample.a && number(node.find("type")) == 3) {
                const auto* child = sample.a->find("motion");
                enter(enter, find_motion(model, ref.archive, string_field(*sample.a, "src"),
                                         string_field(*sample.a, "icon")),
                      child ? number(child->find("timeOffset")) : 0, level + 1);
            }
            if (const auto* children = node.find("children"))
                for (const auto& nested : children->array) visit(visit, nested, level + 1);
        };
        if (const auto* layers = definition->find("layer"))
            for (const auto& node : layers->array) visit_layer(visit_layer, node, depth);
    };
    const auto& primary = model.primary_archive();
    visit_motion(visit_motion, find_motion(model, nullptr, primary.base_chara, primary.base_motion), 0, 0);
}
struct LayerPose {
    std::array<double, 3> position;
    double angle, scale_x = 1, scale_y = 1;
    double slant_x=0, slant_y=0;
    bool flip_x=false, flip_y=false;
    unsigned opacity=255;
};
struct Matrix {
    double a=1, b=0, c=0, d=1;
};
Matrix layer_matrix(const LayerChannels& p, const PsbValue& layer) {
    Matrix m;
    if (p.angle==0 && p.scale_x==1 && p.scale_y==1 && p.slant_x==0 && p.slant_y==0 && !p.flip_x && !p.flip_y)
        return m;
    const auto* order=layer.find("transformOrder");
    constexpr unsigned usual_order[]{0,3,2,1};
    for (unsigned i=0;i<4;++i) {
        const auto op=order ? component(order,i) : usual_order[i];
        const auto old=m;
        if (op==0) {
            if (p.flip_x) { m.a=-m.a; m.c=-m.c; }
            if (p.flip_y) { m.b=-m.b; m.d=-m.d; }
        } else if (op==1 && p.angle!=0) {
            const double radians=p.angle*0.017453292519943295;
            const double co=std::cos(radians), si=std::sin(radians);
            m={co*old.a-si*old.b,si*old.a+co*old.b,co*old.c-si*old.d,si*old.c+co*old.d};
        } else if (op==2) {
            m={old.a*p.scale_x,old.b*p.scale_y,old.c*p.scale_x,old.d*p.scale_y};
        } else if (op==3 && (p.slant_x!=0 || p.slant_y!=0)) {
            m={old.a+p.slant_x*old.b,old.b+p.slant_y*old.a,old.c+p.slant_x*old.d,old.d+p.slant_y*old.c};
        }
    }
    return m;
}
Transform transform(const Transform& parent, const PsbValue& layer, std::uint32_t inheritance,
                    bool xz, const LayerPose& local) {
    const auto [horizontal, vertical, depth] = local.position;
    const auto pos = parent.point(horizontal, parent.xz ? depth : vertical);
    const LayerChannels own{local.angle,local.scale_x,local.scale_y,local.slant_x,local.slant_y,local.flip_x,local.flip_y};
    auto combined=own;
    const auto& p=parent.channels;
    if (inheritance & 4) combined.flip_x^=p.flip_x;
    if (inheritance & 8) combined.flip_y^=p.flip_y;
    if (inheritance & 16) combined.angle+=p.angle;
    if (inheritance & 32) combined.scale_x*=p.scale_x;
    if (inheritance & 64) combined.scale_y*=p.scale_y;
    if (inheritance & 128) combined.slant_x+=p.slant_x;
    if (inheritance & 256) combined.slant_y+=p.slant_y;
    const bool inherit_matrix=(inheritance & 0x1fcu)==0x1fcu;
    auto m=layer_matrix(inherit_matrix ? own : combined,layer);
    if (inherit_matrix)
        m={parent.a*m.a+parent.c*m.b,parent.b*m.a+parent.d*m.b,
           parent.a*m.c+parent.c*m.d,parent.b*m.c+parent.d*m.d};
    unsigned alpha=local.opacity;
    if (inheritance & 0x400u) alpha=alpha*static_cast<unsigned>(std::lround(parent.opacity*255))/255;
    return {m.a,m.b,m.c,m.d,
            pos.x,
            parent.xz ? parent.y + vertical : pos.y,
            parent.xz ? parent.z + (parent.b * horizontal + parent.d * depth) : parent.z + depth,
            alpha/255.,
            xz,
            xz || parent.xz_ancestry,nullptr,combined};
}

using Patch = std::array<Point, 16>;
std::array<double, 4> weights(double t) {
    const double s = 1 - t;
    return {s*s*s, 3*s*s*t, 3*s*t*t, t*t*t};
}
Point evaluate(const Patch& patch, double u, double v) {
    const auto horizontal = weights(u), vertical = weights(v);
    Point point;
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t col = 0; col < 4; ++col) {
            const auto weight = vertical[row] * horizontal[col];
            point.x += weight * patch[row * 4 + col].x;
            point.y += weight * patch[row * 4 + col].y;
        }
    }
    return point;
}
struct PatchBounds {
    double width, height, origin_x, origin_y;
    Point local(Point uv) const {
        return {uv.x * width - origin_x, uv.y * height - origin_y};
    }
};
PatchBounds blank_bounds(std::string_view descriptor) {
    // A blank icon describes its local rect as width:height:originX:originY.
    std::array<int, 4> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto colon = descriptor.find(':');
        const auto field = descriptor.substr(0, colon);
        if (field.empty() || (colon == descriptor.npos) != (i + 1 == values.size()))
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote blank icon dimensions");
        const auto parsed = std::from_chars(field.data(), field.data() + field.size(), values[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != field.data() + field.size())
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote blank icon coordinate");
        if (colon != descriptor.npos) descriptor.remove_prefix(colon + 1);
    }
    if (values[0] <= 0 || values[1] <= 0)
        throw PsbError(PsbErrorCode::invalid, "E-mote blank mesh has empty bounds");
    return {double(values[0]), double(values[1]), double(values[2]), double(values[3])};
}
struct Deformer {
    Transform rest;
    PatchBounds bounds;
    Patch placed;
    const Deformer* parent = nullptr;
    std::uint32_t mesh_division = 0;
    bool active = false;
    bool rigid_to_parent = false;
    Point coordinates(Point world) const {
        // Control points are in model coordinates after this layer's affine
        // transform. Ancestors remain separate links.
        const double dx = world.x - rest.x, dy = world.y - rest.y;
        const double determinant = rest.a * rest.d - rest.b * rest.c;
        if (determinant == 0)
            unsupported("singular E-mote parent mesh transform");
        const double x = (rest.d * dx - rest.c * dy) / determinant;
        const double y = (rest.a * dy - rest.b * dx) / determinant;
        return {(x+bounds.origin_x)/bounds.width,(y+bounds.origin_y)/bounds.height};
    }
    Point warp(Point world) const {
        const auto uv=coordinates(world);
        return evaluate(placed,uv.x,uv.y);
    }
};
const Deformer* nearest_active_mesh(const Deformer* link) {
    while (link && !link->active) link = link->parent;
    return link;
}
Point warp_anchor(Point point, const Deformer* link) {
    for (; link; link = link->parent)
        if (link->active) point = link->warp(point);
    return point;
}

// Direct ancestry is needed only while walking the authored layer tree.
// Draws retain the independent, arena-owned chain of active meshes and rigid
// boundaries after the tree has been walked.
struct LayerMesh {
    const LayerMesh* direct_parent = nullptr;
    const Deformer* inherited = nullptr;
    const Deformer* link = nullptr;
    Patch normalized;
    bool combine = false;
    bool active = false;
    bool rigid_to_parent = false;

    const Deformer* child_chain() const { return link ? link : inherited; }
};

void combine_parent_meshes(LayerMesh& layer, Patch& patch) {
    // Rev3294 StepFrameMeshChain first walks direct parents. An inactive
    // parent contributes no points. Its own meshCombine bit controls whether
    // the scan proceeds beyond it.
    constexpr std::array<float, 4> identity{0.f, 1.f / 3.f, 2.f / 3.f, 1.f};
    for (auto* parent = layer.direct_parent; parent; parent = parent->direct_parent) {
        if (parent->active) {
            if (layer.inherited == parent->link)
                layer.inherited = layer.inherited->parent;
            for (std::size_t i = 0; i < patch.size(); ++i) {
                const auto& raw = parent->normalized[i];
                patch[i].x = (float(raw.x) + float(patch[i].x)) - identity[i % 4];
                patch[i].y = (float(raw.y) + float(patch[i].y)) - identity[i / 4];
                if (!std::isfinite(patch[i].x) || !std::isfinite(patch[i].y))
                    throw PsbError(PsbErrorCode::invalid, "E-mote combined parent mesh is not finite");
            }
        }
        if (!parent->combine) break;
    }
}
std::uint32_t mesh_division(const PsbValue& layer) {
    const double value = number(layer.find("meshDivision"), 8);
    if (!std::isfinite(value))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote mesh division");
    return static_cast<std::uint32_t>(std::clamp(value, 0., double(UINT32_MAX)));
}
MeshGrid sprite_grid(std::uint32_t width, std::uint32_t height, std::uint32_t nominal,
                     float ratio, const Deformer* owner) {
    const float density = static_cast<float>(owner ? owner->mesh_division : nominal) * ratio;
    auto total = density >= 0x1p32f ? UINT32_MAX : static_cast<std::uint32_t>(std::max(0.f, density));
    const auto extent = width + height;
    if (owner) {
        const auto parent_extent = static_cast<std::uint32_t>(owner->bounds.width) +
                                   static_cast<std::uint32_t>(owner->bounds.height);
        total = extent * total / parent_extent;
    }
    const auto x = width * total / extent;
    const auto y = total - x;
    const auto axis = [](std::uint32_t raw) {
        return std::clamp(raw, 1u, max_mesh_divisions - 1) + 1;
    };
    return {axis(x), axis(y)};
}
using ColorCorners = std::array<std::uint32_t,4>;
using ColorBytes = std::array<std::uint8_t,4>;

std::uint32_t interpolate_color(std::uint32_t first, std::uint32_t last, std::uint32_t weight) {
    const auto lanes=[weight](std::uint32_t a, std::uint32_t b) {
        return (((256u-weight)*(a & 0xff00ffu) + weight*(b & 0xff00ffu)) >> 8) & 0xff00ffu;
    };
    return lanes(first,last) | (lanes(first>>8,last>>8)<<8);
}
ColorBytes grid_color(const ColorCorners& corners, MeshGrid grid, unsigned x, unsigned y) {
    const auto wy=256u*y/grid.y;
    const auto left=interpolate_color(corners[0],corners[2],wy);
    const auto right=interpolate_color(corners[1],corners[3],wy);
    const auto color=interpolate_color(left,right,256u*x/grid.x);
    return {std::uint8_t(color>>24),std::uint8_t(color>>16),std::uint8_t(color>>8),std::uint8_t(color)};
}
struct Draw {
    const PsbTexture* tex;
    const PsbIcon* icon;
    Transform transform;
    Point origin{};
    std::size_t priority=0;
    Patch patch{};
    MeshGrid grid{1, 1};
    bool bent = false;
    bool smoothing = false;
    std::vector<std::size_t> clips;
    const Deformer* parent = nullptr;
    const Deformer* rigid_tail = nullptr;
    Point rigid_offset;
    BlendStyle blend;
    std::optional<ColorCorners> corner_colors;
    float blend_parameter = 0;
};
void prepare_draw_mesh(Draw& draw, const LayerMesh& layer) {
    draw.parent = layer.inherited;
    if (!draw.parent) return;
    const Deformer* boundary = draw.parent;
    if (!layer.rigid_to_parent) {
        while (boundary && !boundary->rigid_to_parent) boundary = boundary->parent;
        if (boundary) boundary = boundary->parent;
    }
    draw.rigid_tail = boundary;
    if (!boundary) return;

    Point anchor{draw.transform.x, draw.transform.y};
    for (auto* link = draw.parent; link != boundary; link = link->parent)
        if (link->active) anchor = link->warp(anchor);
    const auto target = warp_anchor(anchor, boundary);
    draw.rigid_offset = {target.x - anchor.x, target.y - anchor.y};
}
const PsbValue* bezier(const PsbValue& content) {
    const auto* mesh = content.find("mesh");
    if (!mesh || mesh->kind == Kind::null)
        return nullptr;
    const auto* bp = mesh->find("bp");
    if (!bp || bp->kind == Kind::null)
        return nullptr;
    if (bp->kind != Kind::array || bp->array.size() != 32)
        unsupported("E-mote Bezier patch requires 16 control points");
    return bp;
}

// Projection and LerpBezierPatch round each binary32 product before the
// following operation. Apply the no-contraction rule only to these products.
float product(float a, float b) {
#if defined(__clang__) && !defined(__FAST_MATH__) && FLT_EVAL_METHOD == 0
#pragma clang fp contract(off)
    return a * b;
#elif defined(SERICA_PSB_X64_ROW_RASTER) && FLT_EVAL_METHOD == 0
    // The x64 scalar path already excludes hardware FMA.
    return a * b;
#else
    volatile float value = a * b;
    return value;
#endif
}
float mesh_lerp(double a, double b, float weight) {
    const float left = static_cast<float>(a);
    if (std::abs(weight) < 0x1p-23f)
        return left;
    return product(left, 1.f - weight) + product(static_cast<float>(b), weight);
}
struct MeshSync {
    Patch patch;
    PatchBounds bounds;
    unsigned mask;
};

std::array<float, 4> binary32_bezier_weights(float t) {
    const float inverse = 1.f - t;
    const float triple = product(3.f, inverse);
    return {product(inverse, product(inverse, inverse)), product(t, product(inverse, triple)),
            product(t, product(t, triple)), product(t, product(t, t))};
}

std::array<float, 2> sample_sync_patch(const Patch& patch, float u, float v) {
    const auto horizontal = binary32_bezier_weights(u);
    const auto vertical = binary32_bezier_weights(v);
    std::array<std::array<float, 2>, 4> columns{};
    for (std::size_t col = 0; col < 4; ++col) {
        for (std::size_t row = 0; row < 4; ++row) {
            const auto& control = patch[row * 4 + col];
            columns[col][0] += product(product(static_cast<float>(control.x), horizontal[col]), vertical[row]);
            columns[col][1] += product(product(static_cast<float>(control.y), horizontal[col]), vertical[row]);
        }
    }
    return {(columns[0][0] + columns[1][0]) + (columns[2][0] + columns[3][0]),
            (columns[0][1] + columns[1][1]) + (columns[2][1] + columns[3][1])};
}

void synchronize_child(const MeshSync& sync, bool parent_xz, std::uint32_t inheritance, LayerPose& child) {
    // The parent patch is normalized relative to its authored image bounds
    // and current origin offsets. The result is still in parent-local
    // coordinates. The rest of the layer walk applies the parent's matrix.
    const auto width = static_cast<float>(sync.bounds.width);
    const auto height = static_cast<float>(sync.bounds.height);
    const auto ox = static_cast<float>(sync.bounds.origin_x);
    const auto oy = static_cast<float>(sync.bounds.origin_y);
    const float u = (static_cast<float>(child.position[0]) + ox) / width;
    auto& vertical = child.position[parent_xz ? 2 : 1];
    const float v = (static_cast<float>(vertical) + oy) / height;
    const auto [x, y] = sample_sync_patch(sync.patch, u, v);
    child.position[0] = product(x, width) - ox;
    vertical = product(y, height) - oy;

    const bool rotate = (sync.mask & 2) && (inheritance & (1u << 4));
    const auto scale_axes = (sync.mask & 4) ? inheritance & 0x60u : 0u;
    if (rotate || scale_axes) {
        constexpr float step = 0.0001f;
        const auto left = sample_sync_patch(sync.patch, u - step, v);
        const auto right = sample_sync_patch(sync.patch, u + step, v);
        const auto below = sample_sync_patch(sync.patch, u, v - step);
        const auto above = sample_sync_patch(sync.patch, u, v + step);
        const float dx = right[0] - left[0], dy = right[1] - left[1];
        if (rotate) {
            const float tangent = std::atan2(dy, dx) + std::atan2(below[0] - above[0], above[1] - below[1]);
            child.angle = static_cast<float>(child.angle + product(product(tangent, .5f), 360.f) /
                6.283185307179586);
        }
        if (scale_axes) {
            const auto area = [&](const std::array<float, 2>& s) {
                return std::abs(product(dx, s[1] - left[1]) - product(dy, s[0] - left[0]));
            };
            const float scale = std::sqrt(area(below) + area(above)) / (2 * step);
            if (scale_axes & (1u << 5)) child.scale_x = product(static_cast<float>(child.scale_x), scale);
            if (scale_axes & (1u << 6)) child.scale_y = product(static_cast<float>(child.scale_y), scale);
        }
    }
    if (!std::isfinite(child.position[0]) || !std::isfinite(vertical) ||
        !std::isfinite(child.angle) || !std::isfinite(child.scale_x) || !std::isfinite(child.scale_y))
        unsupported("non-finite E-mote XZ mesh synchronization");
}

struct Knot {
    float x, y, curvature;
};
using Spline = std::vector<Knot>;
using MeshCurve = std::vector<Spline>;

float curve_number(const PsbValue& v) {
    if (v.kind != Kind::real && v.kind != Kind::integer)
        unsupported("E-mote curves require numeric values");
    const float n = static_cast<float>(number(&v));
    if (!std::isfinite(n))
        unsupported("E-mote curve value exceeds the finite binary32 domain");
    return n;
}
void charge_curve_points(std::size_t points, std::size_t& remaining) {
    if (points > remaining)
        throw PsbError(PsbErrorCode::limit, "E-mote curve point budget exceeded");
    remaining -= points;
}
Spline read_spline(const PsbValue& segment, std::size_t& remaining) {
    const auto* x = segment.find("x");
    const auto* y = segment.find("y");
    const auto* p = segment.find("p");
    if (!x || !y || !p || x->kind != Kind::array || y->kind != Kind::array ||
        p->kind != Kind::array || x->array.size() < 2 || x->array.size() != y->array.size() ||
        x->array.size() != p->array.size())
        unsupported("E-mote spline requires matching x/y/p arrays with at least two knots");
    charge_curve_points(x->array.size(), remaining);
    Spline knots;
    knots.reserve(x->array.size());
    for (std::size_t i = 0; i < x->array.size(); ++i) {
        Knot k{curve_number(x->array[i]), curve_number(y->array[i]), curve_number(p->array[i])};
        if (!knots.empty() && !(knots.back().x < k.x))
            unsupported("E-mote spline requires strictly increasing knot times");
        knots.push_back(k);
    }
    return knots;
}
MeshCurve read_curve(const PsbValue& entry, std::size_t& remaining) {
    if (entry.kind != Kind::array || entry.array.empty())
        unsupported("E-mote easing requires a nonempty array of spline segments");
    MeshCurve curve;
    for (const auto& segment : entry.array) {
        auto knots = read_spline(segment, remaining);
        // The native reader retains its current segment on shared edges.
        if (!curve.empty() &&
            (curve.back().back().x != knots.front().x || curve.back().back().y != knots.front().y))
            unsupported("discontinuous E-mote easing segments are unsupported");
        curve.push_back(std::move(knots));
    }
    return curve;
}
float project_spline(const Spline& knots, float t) {
    if (t <= knots.front().x) return knots.front().y;
    if (t >= knots.back().x) return knots.back().y;
    const auto upper = std::lower_bound(std::next(knots.begin()), knots.end(), t,
                                        [](const Knot& knot, float time) { return knot.x < time; });
    const auto& right = *upper;
    const auto& left = *std::prev(upper);
    const float h = right.x - left.x;
    const float b = (t - left.x) / h, a = 1.f - b;
    const float linear = product(b, right.y) + product(a, left.y);
    const float left_term = product(left.curvature, product(a, product(a, a)) - a);
    const float right_term = product(right.curvature, product(b, product(b, b)) - b);
    const float correction = product(product(h, h), right_term + left_term) / 6.f;
    const float projected = linear + correction;
    if (!std::isfinite(projected))
        unsupported("E-mote spline projection exceeds the finite binary32 domain");
    return projected;
}
float project_curve(const MeshCurve& curve, float t) {
    const auto segment =
        std::lower_bound(curve.begin(), curve.end(), t,
                         [](const auto& knots, float time) { return knots.back().x < time; });
    if (segment == curve.end() || t < segment->front().x)
        unsupported("E-mote easing does not cover this frame fraction");
    return project_spline(*segment, t);
}
struct CoordinatePath {
    std::vector<float> time;
    std::vector<std::array<float, 2>> control;
    std::vector<Spline> splines;
};
CoordinatePath read_coordinate_path(const PsbValue& path, std::size_t& remaining) {
    const auto* x = path.find("x");
    const auto* y = path.find("y");
    const auto* t = path.find("t");
    const auto* s = path.find("s");
    if (!x || !y || !t || !s || x->kind != Kind::array || y->kind != Kind::array ||
        t->kind != Kind::array || s->kind != Kind::array || s->array.empty() ||
        t->array.size() != s->array.size() + 1 || x->array.size() != 3 * s->array.size() + 1 ||
        y->array.size() != x->array.size())
        unsupported("invalid E-mote coordinate path arrays");
    charge_curve_points(x->array.size(), remaining);
    CoordinatePath result;
    for (const auto& time : t->array) {
        const float value = curve_number(time);
        if (!result.time.empty() && !(result.time.back() < value))
            unsupported("E-mote coordinate path requires strictly increasing segment times");
        result.time.push_back(value);
    }
    for (std::size_t i = 0; i < x->array.size(); ++i)
        result.control.push_back({curve_number(x->array[i]), curve_number(y->array[i])});
    for (const auto& spline : s->array)
        result.splines.push_back(read_spline(spline, remaining));
    return result;
}
std::array<float, 2> project_coordinate_path(const CoordinatePath& path, float t) {
    if (t < path.time.front() || t > path.time.back())
        unsupported("E-mote coordinate path does not cover the eased frame fraction");
    const auto right = std::lower_bound(std::next(path.time.begin()), path.time.end(), t);
    const auto segment = static_cast<std::size_t>(right - path.time.begin() - 1);
    const float left = path.time[segment];
    const float u = project_spline(path.splines[segment], (t - left) / (*right - left));
    const auto weights = binary32_bezier_weights(u);
    std::array<float, 2> point{};
    for (std::size_t j = 0; j < weights.size(); ++j) {
        const auto& control = path.control[3 * segment + j];
        for (std::size_t axis = 0; axis < point.size(); ++axis)
            point[axis] += product(weights[j], control[axis]);
    }
    if (!std::all_of(point.begin(), point.end(), [](float v) { return std::isfinite(v); }))
        unsupported("E-mote coordinate path exceeds the finite binary32 domain");
    return point;
}
class Scene {
public:
    Scene(const PsbModel& m, const Pose& p, PointShapes* points = nullptr,
          const std::vector<std::string>* wanted_points = nullptr,
          const PointPath* point_path = nullptr)
        : model(m), pose(p), points(points), wanted_points(wanted_points),
          point_path(point_path) {}
    void build() {
        const auto& primary = model.primary_archive();
        visit_motion(nullptr, primary.base_chara, primary.base_motion, {}, 0, 0, nullptr,pose.color);
    }
private:
    void visit_motion(const PsbModel* owner, std::string_view chara, std::string_view name, Transform t, double frame,
                      unsigned depth, const LayerMesh* parent,const std::array<float,4>& tint) {
        const auto ref = find_motion(model, owner, chara, name);
        const auto* m = ref.value;
        if (!m)
            throw PsbError(PsbErrorCode::invalid,
                           ("unresolved E-mote child motion: " + std::string(chara) + "/" +
                            std::string(name)).c_str());
        const auto* layers = m->find("layer");
        if (!layers || layers->kind != Kind::array)
            throw PsbError(PsbErrorCode::invalid, "missing E-mote motion layers");
        frame = parameter_frame(*m, *m, pose, frame);
        Scope scope;
        scope.tint=tint;
        const auto first=draws.size();
        const PsbValue* priority=nullptr;
        if (!points) {
            if (const auto* keys=m->find("priority"); keys && !keys->array.empty()) {
                const auto next=std::upper_bound(keys->array.begin(),keys->array.end(),frame,
                    [](double t,const PsbValue& key){return t<number(key.find("time"));});
                if (next!=keys->array.begin()) priority=std::prev(next)->find("content");
            }
        }
        if (priority && priority->kind==Kind::array) {
            const auto& order=priority->array;
            if (order.size()>65536) throw PsbError(PsbErrorCode::limit,"E-mote priority list exceeds layer budget");
            for (std::size_t i=0;i<order.size();++i)
                if (order[i].kind!=Kind::integer || order[i].integer!=static_cast<std::int64_t>(order.size()-1-i)) {
                    scope.reorder=true;
                    break;
                }
        }
        for (const auto& layer : layers->array)
            visit(layer, *ref.archive, *m, t, frame, depth, scope, parent);
        if (scope.reorder) {
            if (scope.ranges.size()!=priority->array.size())
                throw PsbError(PsbErrorCode::invalid,"E-mote priority count differs from layer count");
            std::vector<bool> used(scope.ranges.size());
            auto rank=first;
            for (auto it=priority->array.rbegin();it!=priority->array.rend();++it) {
                const auto n=it->integer;
                if (it->kind!=Kind::integer || n<0 || static_cast<std::uint64_t>(n)>=used.size() || used[n])
                    throw PsbError(PsbErrorCode::invalid,"invalid E-mote priority layer index");
                used[n]=true;
                const auto [lo,hi]=scope.ranges[n];
                for (auto i=lo;i<hi;++i) draws[i].priority=rank+(draws[i].priority-lo);
                rank+=hi-lo;
            }
        }
        if (!scope.references.empty()) {
            std::stable_sort(scope.layers.begin(), scope.layers.end(),
                [](const auto& a, const auto& b) { return a.first < b.first; });
        }
        for (const auto& local : scope.references) {
            auto& members = masks.at(local.first);
            for (const auto& label : local.second->array) {
                const auto first = std::lower_bound(scope.layers.begin(), scope.layers.end(),
                    std::string_view(label.string), [](const auto& range, std::string_view key) {
                        return range.first < key;
                    });
                for (auto it = first; it != scope.layers.end() && it->first == label.string; ++it) {
                    const auto range = it->second.second - it->second.first;
                    if (range > 65536 - mask_member_count)
                        throw PsbError(PsbErrorCode::limit, "E-mote stencil reference budget exceeded");
                    mask_member_count += range;
                    for (std::size_t i = it->second.first; i < it->second.second; ++i)
                        members.push_back(i);
                }
            }
            std::sort(members.begin(), members.end());
            members.erase(std::unique(members.begin(), members.end()), members.end());
        }
    }
public:
    std::vector<Draw> draws;
    std::vector<std::vector<std::size_t>> masks;

private:
    struct Scope {
        std::vector<std::pair<std::string_view, std::pair<std::size_t, std::size_t>>> layers;
        std::vector<std::pair<std::size_t, const PsbValue*>> references;
        std::array<float,4> tint{};
        bool reorder=false;
        std::vector<std::pair<std::size_t,std::size_t>> ranges;
    };
    std::vector<std::size_t> clips;

    const PsbModel& model;
    const Pose& pose;
    PointShapes* points;
    const std::vector<std::string>* wanted_points = nullptr;
    const PointPath* point_path = nullptr;
    std::deque<Deformer> deformers;
    std::deque<MeshSync> mesh_sync;
    unsigned visits = 0;
    std::size_t mask_member_count = 0;
    std::map<const PsbValue*, MeshCurve> easing_curves;
    std::map<const PsbValue*, CoordinatePath> coordinate_paths;
    std::size_t remaining_curve_points = 65536;
    float easing_weight(const PsbModel& archive, const PsbValue* index, float t) {
        if (!index || index->kind == Kind::null)
            return t;
        if (index->kind != Kind::integer || index->integer < 0 ||
            static_cast<std::uint64_t>(index->integer) >= archive.easing.size())
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote keyframe easing index");
        const auto& curve = archive.easing[static_cast<std::size_t>(index->integer)];
        auto it = easing_curves.find(&curve);
        if (it == easing_curves.end())
            it = easing_curves.emplace(&curve, read_curve(curve, remaining_curve_points)).first;
        return project_curve(it->second, t);
    }
    float sample_scalar(const PsbModel& archive,const Sample& pair,const FrameFields& a,const FrameFields& b,
                        unsigned bits,const char* key,float fallback,unsigned curve_bit=0,const char* curve="") {
        const float first=static_cast<float>(number(a.get(bits,key),fallback));
        if (pair.a==pair.b) return first;
        const float last=static_cast<float>(number(b.get(bits,key),fallback));
        if (first==last) return first;
        const float w=easing_weight(archive,a.get(curve_bit,curve),static_cast<float>(pair.fraction));
        return product(first,1.f-w)+product(last,w);
    }
    double sample_angle(const PsbModel& archive,const Sample& pair,const FrameFields& a,const FrameFields& b) {
        const float from=static_cast<float>(number(a.get(16,"angle")));
        if (pair.a==pair.b) return from;
        const float to=static_cast<float>(number(b.get(16,"angle")));
        if (from==to) return from;
        float last=to;
        if (last-from>180.f) last-=360.f;
        else if (from-last>180.f) last+=360.f;
        float result=from;
        if (last!=from) {
            const float w=easing_weight(archive,a.get(1u<<12,"acc"),static_cast<float>(pair.fraction));
            result=product(from,1.f-w)+product(last,w);
        }
        return result<0 ? result+360.f : result>=360.f ? result-360.f : result;
    }
    unsigned sample_opacity(const Sample& pair,const FrameFields& a,const FrameFields& b) const {
        const auto read=[](const FrameFields& f) {
            const double value=number(f.get(1u<<10,"opa"),255);
            if (value<INT32_MIN || value>UINT32_MAX)
                throw PsbError(PsbErrorCode::invalid,"invalid E-mote frame opacity");
            return static_cast<unsigned>(static_cast<std::int64_t>(value)) & 255u;
        };
        const auto first=read(a);
        if (pair.a==pair.b) return first;
        const auto last=read(b);
        if (first==last) return first;
        const auto w=static_cast<float>(pair.fraction);
        return static_cast<unsigned>(std::round(product(static_cast<float>(first),1.f-w)+product(static_cast<float>(last),w)));
    }
    std::optional<std::uint32_t> sample_color(const PsbModel& archive,const Sample& pair,
                                              const FrameFields& a,const FrameFields& b,unsigned mode,
                                              std::optional<ColorCorners>& gradient) {
        const auto* f=a.get(1u<<9,"color");
        const auto* g=pair.a==pair.b ? f : b.get(1u<<9,"color");
        if (!f && !g) return std::nullopt;
        const auto decode=[mode](const PsbValue* field) {
            if (!field || field->kind==Kind::null) return mode & 16u ? 0x808080ffu : 0xffffffffu;
            const double n=number(field);
            if (n<INT32_MIN || n>UINT32_MAX || n!=std::trunc(n))
                throw PsbError(PsbErrorCode::invalid,"invalid E-mote packed frame color");
            return static_cast<std::uint32_t>(static_cast<std::int64_t>(n));
        };
        const auto weight=[&] {
            const float value=easing_weight(archive,a.get(1u<<15,"occ"),static_cast<float>(pair.fraction));
            return static_cast<std::uint32_t>(std::clamp(std::ldexp(double(value),8),0.,double(UINT32_MAX)));
        };
        if ((f && f->kind==Kind::array) || (g && g->kind==Kind::array)) {
            const auto corners=[&](const PsbValue* field) {
                ColorCorners result;
                if (field && field->kind==Kind::array) {
                    if (field->array.size()<result.size())
                        throw PsbError(PsbErrorCode::invalid,"incomplete E-mote frame color corners");
                    for (unsigned i=0;i<result.size();++i) result[i]=decode(&field->array[i]);
                } else result.fill(decode(field));
                return result;
            };
            auto result=corners(f);
            if (f!=g) {
                const auto next=corners(g);
                if (result!=next) {
                    const auto w=weight();
                    for (unsigned i=0;i<result.size();++i)
                        result[i]=interpolate_color(result[i],next[i],w);
                }
            }
            if (!std::all_of(result.begin()+1,result.end(),[&](auto c){return c==result[0];}))
                gradient=result;
            return result[0];
        }
        const auto first=decode(f);
        if (f==g) return first;
        const auto last=decode(g);
        if (first==last) return first;
        return interpolate_color(first,last,weight());
    }
    std::array<double, 3> sample_position(const PsbModel& archive,const Sample& pair,
                                          const FrameFields& a_fields,const FrameFields& b_fields,bool xz) {
        const auto* from = a_fields.get(2,"coord");
        std::array<double, 3> first{}, end{};
        if (from) for (unsigned i=0;i<first.size();++i) first[i]=component(from,i);
        if (pair.a==pair.b) return first;
        const auto* to = b_fields.get(2,"coord");
        for (unsigned i = 0; i < first.size(); ++i) {
            end[i] = component(to, i);
        }
        if (first == end)
            return first;
        const auto* path = a_fields.get(1u << 16,"cp");
        const auto* easing = a_fields.get(1u << 11,"ccc");
        if (!path && !easing)
            return {lerp(first[0], end[0], pair.fraction), lerp(first[1], end[1], pair.fraction),
                    lerp(first[2], end[2], pair.fraction)};

        if (std::abs(pair.fraction) < 0x1p-23f)
            return first;
        const float f = easing_weight(archive, easing, static_cast<float>(pair.fraction));
        std::array<float, 3> a{}, b{};
        std::array<double, 3> result{};
        for (unsigned i = 0; i < result.size(); ++i) {
            a[i] = static_cast<float>(first[i]);
            b[i] = static_cast<float>(end[i]);
            result[i] = product(a[i], 1.f - f) + product(b[i], f);
        }
        if (path && path->kind!=Kind::null) {
            auto it = coordinate_paths.find(path);
            if (it == coordinate_paths.end())
                it = coordinate_paths.emplace(path, read_coordinate_path(*path, remaining_curve_points)).first;
            const auto [u, v] = project_coordinate_path(it->second, f);
            const unsigned axis = xz ? 2 : 1;
            const float dx = b[0] - a[0], dy = b[axis] - a[axis];
            result[0] = (a[0] + product(u, dx)) - product(v, dy);
            result[axis] = product(v, dx) + (a[axis] + product(u, dy));
        }
        if (!std::all_of(result.begin(), result.end(), [](double v) { return std::isfinite(v); }))
            unsupported("E-mote interpolated coordinate exceeds the finite binary32 domain");
        return result;
    }
    void collect_sprite(const PsbModel& archive, const PsbValue& layer, const Sample& pair,
                        const FrameFields& a,const FrameFields& b,const std::array<float,4>& tint,
                        std::string_view src, std::string_view icon, Transform& t, LayerMesh& mesh_layer,
                        double mesh_type) {
        const bool mesh_transform = mesh_type != 0;
        const auto* sync_mask = layer.find("meshSyncChildMask");
        const auto flags = sync_mask && sync_mask->kind == Kind::integer
            ? static_cast<std::uint32_t>(sync_mask->integer) : 0u;
        const bool child_sync = mesh_type == 1 && (flags & 1);
        const bool xy_sync = !t.xz && mesh_type == 1 && (flags & 8);
        if (points && !xy_sync && !child_sync) return;
        if (t.xz_ancestry && mesh_type != 0 && mesh_type != 1)
            unsupported("unsupported E-mote XZ mesh chain mode");
        const auto* combinator = layer.find("meshCombinator");
        const bool owns_mesh = mesh_type == 1 && combinator && combinator->kind != Kind::null;
        // OverwriteLayerMesh marks the receiver even on its neutral/null path.
        // That path clears the mesh rather than resuming the frame-authored BP.
        const auto mesh_override = owns_mesh ? combined_patch(archive, layer, pose.variables) : std::nullopt;
        const auto* first = owns_mesh ? nullptr : bezier(*pair.a);
        const auto* next = pair.a==pair.b ? first : owns_mesh ? nullptr : bezier(*pair.b);
        const bool has_patch = mesh_override || first || next;
        Patch patch{};
        if (mesh_override) {
            for (std::size_t i = 0; i < patch.size(); ++i)
                patch[i] = {(*mesh_override)[2*i], (*mesh_override)[2*i+1]};
        } else if (first || next) {
            const auto* mesh = pair.a->find("mesh");
            const auto* easing = mesh && pair.a != pair.b ? mesh->find("cc") : nullptr;
            const float weight = easing_weight(archive, easing, static_cast<float>(pair.fraction));
            for (std::size_t i = 0; i < patch.size(); ++i) {
                const double u = (i % 4) / 3., v = (i / 4) / 3.;
                patch[i] = {mesh_lerp(component(first, 2*i, u), component(next, 2*i, u), weight),
                            mesh_lerp(component(first, 2*i+1, v), component(next, 2*i+1, v), weight)};
            }
        }
        PatchBounds bounds{};
        const PsbTexture* texture = nullptr;
        const PsbIcon* slice = nullptr;
        if (src != "blank") {
            const auto ref = find_icon(model, archive, src, icon);
            if (!ref.icon)
                throw PsbError(PsbErrorCode::invalid, "missing E-mote atlas icon");
            slice = ref.icon;
            texture = ref.texture;
            if (!slice->width || !slice->height || slice->width > texture->width || slice->height > texture->height ||
                slice->left > texture->width - slice->width || slice->top > texture->height - slice->height)
                throw PsbError(PsbErrorCode::invalid, "E-mote icon outside atlas");
            bounds = {double(slice->width), double(slice->height), slice->origin_x, slice->origin_y};
        } else if (has_patch) {
            bounds = blank_bounds(icon);
        }
        bounds.origin_x+=number(a.get(1,"ox"));
        bounds.origin_y+=number(a.get(1,"oy"));
        if (has_patch && child_sync) {
            mesh_sync.push_back({patch, bounds, flags});
            t.sync = &mesh_sync.back();
        }
        // The normalized points of this layer remain available to a direct
        // descendant's combination. Build the drawable patch separately.
        mesh_layer.active = has_patch && xy_sync && t.opacity > 0;
        if (mesh_layer.active) {
            mesh_layer.normalized = patch;
            if (mesh_layer.combine) combine_parent_meshes(mesh_layer, patch);
            auto placed = patch;
            for (auto& point : placed) {
                point = bounds.local(point);
                point = t.point(point.x, point.y);
            }
            deformers.push_back({t, bounds, placed, mesh_layer.inherited, mesh_division(layer),
                                 true, mesh_layer.rigid_to_parent});
            mesh_layer.link = &deformers.back();
        }

        if (points || !slice || t.opacity<=0) return;
        Draw d{};
        d.smoothing = pose.smoothing;
        d.tex = texture;
        d.icon = slice;
        d.origin = {bounds.origin_x,bounds.origin_y};
        d.priority = draws.size();
        d.transform = t;
        d.bent = mesh_type == 1 && has_patch;
        d.patch = patch;
        d.clips = clips;
        prepare_draw_mesh(d, mesh_layer);
        const auto mode = number(a.get(1u<<17,"bm"), 16);
        if (mode < 0 || mode > 65535 || mode != std::trunc(mode))
            throw PsbError(PsbErrorCode::invalid, "invalid E-mote blend mode");
        const auto color=sample_color(archive,pair,a,b,static_cast<unsigned>(mode),d.corner_colors);
        d.blend = make_blend_style(static_cast<unsigned>(mode), color, tint, t.opacity);
        if (d.corner_colors) {
            for (auto& corner:*d.corner_colors) corner=modulate_frame_color(corner,tint);
            const double rgb=static_cast<unsigned>(mode)&16u ? 2.0 : 1.0;
            d.blend.gain={rgb,rgb,rgb,1.0};
        }
        if (spatial_mode(d.blend.mode))
            d.blend_parameter = static_cast<float>(number(a.get(1u<<30,"bp")));
        d.blend.grayscale=static_cast<unsigned>(std::clamp(pose.grayscale,0.f,1.f)*255.f)/255.0;
        const auto* grid_owner = nearest_active_mesh(mesh_layer.inherited);
        if (d.bent || grid_owner)
            d.grid = sprite_grid(slice->width, slice->height, mesh_division(layer), pose.mesh_ratio,
                                 mesh_transform ? nullptr : grid_owner);
        if (draws.size() >= 4096)
            throw PsbError(PsbErrorCode::limit, "E-mote drawable layer budget exceeded");
        draws.push_back(std::move(d));
    }
    void visit(const PsbValue& layer, const PsbModel& archive, const PsbValue& m, Transform t, double frame, unsigned depth,
               Scope& scope, const LayerMesh* parent) {
        if (depth > 96 || ++visits > 65536)
            throw PsbError(PsbErrorCode::limit, "E-mote motion expansion limit");
        if (points && point_path && point_path->layers.find(&layer) == point_path->layers.end())
            return;
        const auto layer_index=scope.ranges.size();
        if (scope.reorder) scope.ranges.emplace_back(draws.size(),draws.size());
        const auto pair = select_frame(layer, m, pose, frame);
        if (!pair.a) {
            if (const auto* children=layer.find("children"))
                for (const auto& child:children->array)
                    visit(child,archive,m,t,frame,depth+1,scope,parent);
            return;
        }
        const auto coordinate = number(layer.find("coordinate"));
        if (coordinate != 0 && coordinate != 1)
            unsupported("unsupported E-mote layer coordinate mode");
        const bool xz = coordinate == 1;
        const Transform ancestor = t;
        const auto* mask = layer.find("inheritMask");
        const auto inheritance = mask && mask->kind == Kind::integer
            ? static_cast<std::uint32_t>(mask->integer) : 0x7fcu;
        const FrameFields a(*pair.a);
        const FrameFields b=pair.a==pair.b ? a : FrameFields(*pair.b);
        LayerPose local{sample_position(archive,pair,a,b,xz),sample_angle(archive,pair,a,b),
                        sample_scalar(archive,pair,a,b,0x60,"zx",1,1u<<13,"zcc"),
                        sample_scalar(archive,pair,a,b,0x60,"zy",1,1u<<13,"zcc"),
                        sample_scalar(archive,pair,a,b,0x180,"sx",0,1u<<14,"scc"),
                        sample_scalar(archive,pair,a,b,0x180,"sy",0,1u<<14,"scc"),
                        bool_field(a.get(0xc,"fx")),bool_field(a.get(0xc,"fy")),sample_opacity(pair,a,b)};
        if (t.sync) synchronize_child(*t.sync, t.xz, inheritance, local);
        t = transform(t,layer,inheritance,xz,local);
        const double type = number(layer.find("type"));
        const double mesh_transform = number(layer.find("meshTransform"));
        const bool need_sprite = !points || mesh_transform == 1;
        const auto src = string_field(*pair.a, "src");
        const auto icon = string_field(*pair.a, "icon");
        const auto begin_draw = points ? draws.size() : draws.size();
        LayerMesh mesh_layer;
        mesh_layer.direct_parent = parent;
        mesh_layer.inherited = parent ? parent->child_chain() : nullptr;
        mesh_layer.combine = bool_field(layer.find("meshCombine"));
        const bool inherit_vertices = (inheritance & 0x02000000u) != 0;
        mesh_layer.rigid_to_parent = mesh_layer.inherited && !inherit_vertices;
        if (points && (type == 1 || type == 5) && number(layer.find("shape")) == 0) {
            const auto label = string_field(layer, "label");
            const bool wanted = !label.empty() &&
                (!wanted_points || std::binary_search(wanted_points->begin(), wanted_points->end(), label));
            if (wanted) {
                const auto point = warp_anchor({t.x, t.y}, mesh_layer.inherited);
                points->try_emplace(std::string(label), std::array<float,2>{float(point.x), float(point.y)});
            }
        }
        const bool stencil=!points && type==12 && t.opacity>0;
        if (stencil) {
            const auto* refs = layer.find("stencilCompositeMaskLayerList");
            if (src != "blank" || number(layer.find("stencilType")) != 5 || !refs ||
                refs->kind != Kind::array)
                unsupported("unsupported E-mote stencil operation");
            if (masks.size() >= 128)
                throw PsbError(PsbErrorCode::limit, "E-mote stencil count exceeded");
            clips.push_back(masks.size());
            scope.references.emplace_back(masks.size(), refs);
            masks.emplace_back();
        }
        if (need_sprite && (type==0 || type==12) && (t.opacity>0 || points))
            collect_sprite(archive, layer, pair, a, b, scope.tint,src, icon, t, mesh_layer,
                           mesh_transform);
        if (!mesh_layer.link && mesh_layer.rigid_to_parent) {
            Deformer boundary{};
            boundary.parent = mesh_layer.inherited;
            boundary.rigid_to_parent = true;
            deformers.push_back(boundary);
            mesh_layer.link = &deformers.back();
        }
        // The direct parent still owns stencil scope, visibility and the vertex chain.
        // Bit 22 makes only its frame transform transparent to descendants.
        const auto& child_transform = (inheritance & 0x00400000u) ? ancestor : t;
        if (type == 3) {
            const auto* child = pair.a->find("motion");
            constexpr std::array<float,4> neutral{128,128,128,255};
            visit_motion(&archive, src, icon, child_transform, child ? number(child->find("timeOffset")) : 0,
                         depth + 1, &mesh_layer,(inheritance & 0x200u) ? scope.tint : neutral);
        } else if (type != 0 && type != 1 && type != 2 && type != 5 && type != 12) {
            unsupported("unsupported E-mote layer type");
        }

        // A stencil names a layer's own pixels. A submotion contributes all
        // of its evaluated drawables, but its host layer's separately attached
        // children are not part of that source. One such child can itself be
        // the stencil that references this layer.
        if (!points)
            scope.layers.emplace_back(string_field(layer, "label"), std::make_pair(begin_draw, draws.size()));
        if (scope.reorder) scope.ranges[layer_index].second=draws.size();
        if (const auto* children = layer.find("children"))
            for (const auto& child : children->array)
                visit(child, archive, m, child_transform, frame, depth + 1, scope, &mesh_layer);
        if (stencil)
            clips.pop_back();
    }
};
struct Vertex {
    Point pos;
    double u, v;
};
Point unwarped_point(const Draw& d,double u,double v) {
    const Point uv = d.bent ? evaluate(d.patch, u, v) : Point{u,v};
    return d.transform.point(uv.x * d.icon->width - d.origin.x,
                             uv.y * d.icon->height - d.origin.y);
 }
Vertex vertex(const Draw& d,const Transform& viewport,double u,double v) {
    auto point=unwarped_point(d,u,v);
    for (auto* link = d.parent; link != d.rigid_tail; link = link->parent)
        if (link->active) point = link->warp(point);
    if (d.rigid_tail) {
        point.x += d.rigid_offset.x;
        point.y += d.rigid_offset.y;
    }
    return {viewport.point(point.x, point.y), u, v};
}
Transform canvas_transform(const PsbModel& model,const Pose& pose,unsigned width,unsigned height) {
    const double a = pose.scale * std::cos(pose.rot), b = pose.scale * std::sin(pose.rot);
    const bool mirror = bool_field(model.metadata.find("mirror"));
    return {mirror ? -a : a, mirror ? -b : b, -b, a,
            width*.5+pose.x-model.screen.origin_x,height*.5+pose.y-model.screen.origin_y};
}
template<class MakeVertex,class OnTriangle>
void visit_grid_rows(MeshGrid grid,MakeVertex&& make_vertex,OnTriangle&& triangle) {
    using Value=decltype(make_vertex(0.,0.));
    std::array<Value,max_mesh_divisions+1> first_row,second_row;
    auto* top=&first_row;
    auto* bottom=&second_row;
    const auto row=[&](auto& out,unsigned j) {
        const double v = double(j) / grid.y;
        for (unsigned i=0;i<=grid.x;++i) out[i]=make_vertex(double(i)/grid.x,v);
    };
    row(*top,0);
    for (unsigned j=0;j<grid.y;++j) {
        row(*bottom,j+1);
        for (unsigned i=0;i<grid.x;++i) {
            triangle((*top)[i],(*bottom)[i],(*top)[i+1]);
            triangle((*top)[i+1],(*bottom)[i],(*bottom)[i+1]);
        }
        std::swap(top,bottom);
    }
}
template<class OnVertex,class OnTriangle>
void visit_grid(const Draw& d,const Transform& viewport,OnVertex&& on_vertex,OnTriangle&& triangle) {
    visit_grid_rows(d.grid,[&](double u,double v) {
        auto point=vertex(d,viewport,u,v);
        on_vertex(point);
        return point;
    },triangle);
}
template<class Begin,class Member,class End>
void visit_masks(const Scene& scene,unsigned width,unsigned height,Begin&& begin,
                 Member&& member, End&& end) {
    std::vector<std::uint8_t> state(scene.masks.size());
    std::uint64_t bytes=0;
    const auto prepare=[&](auto& self,std::size_t id)->void {
        if(state.at(id)==1)throw PsbError(PsbErrorCode::invalid,"cyclic E-mote stencil dependency");
        if(state[id]==2)return;
        state[id]=1;
        bytes+=std::uint64_t(width)*height;
        if(bytes>64u*1024*1024)throw PsbError(PsbErrorCode::limit,"E-mote stencil pixel budget exceeded");
        begin(id);
        for(auto index:scene.masks[id]) {
            const auto& d=scene.draws.at(index);
            for(auto nested:d.clips)self(self,nested);
            member(id,index);
        }
        end(id);
        state[id]=2;
    };
    for(const auto& d:scene.draws)for(auto id:d.clips)prepare(prepare,id);
}
bool color_z_less(const Draw& a,const Draw& b) {
    return a.transform.z==b.transform.z ? a.priority<b.priority : a.transform.z<b.transform.z;
}
double edge(Point a, Point b, Point p) {
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}
bool top_left(Point a, Point b) {
    return a.y > b.y || (a.y == b.y && a.x < b.x);
}
// Match the atlas boundary used by GLES GL_CLAMP_TO_EDGE.
std::array<double,4> linear_sample(const Draw& d, double u, double v) {
    const double x = std::clamp(d.icon->left + u * d.icon->width - .5, 0., double(d.tex->width - 1));
    const double y = std::clamp(d.icon->top + v * d.icon->height - .5, 0., double(d.tex->height - 1));
    const auto x0 = static_cast<unsigned>(x), y0 = static_cast<unsigned>(y);
    const auto x1 = std::min(x0 + 1, d.tex->width - 1), y1 = std::min(y0 + 1, d.tex->height - 1);
    const double fx = x - x0, fy = y - y0;
    const auto at = [&](unsigned tx, unsigned ty) {
        return d.tex->rgba.data() + 4 * (std::size_t(ty) * d.tex->width + tx);
    };
    const auto a=at(x0,y0),b=at(x1,y0),c=at(x0,y1),e=at(x1,y1);
    std::array<double,4> value;
    for(unsigned i=0;i<4;++i) value[i]=(a[i]*(1-fx)+b[i]*fx)*(1-fy)+(c[i]*(1-fx)+e[i]*fx)*fy;
    return value;
}
template<bool gradient>
void triangle(const Draw& d, MutableRgbaPixels out, Vertex a, Vertex b, Vertex c,
              std::uint64_t& work, const std::vector<std::vector<unsigned char>>& masks,
              std::vector<unsigned char>* mask, const SpatialCapture* spatial = nullptr) {
    double area = edge(a.pos, b.pos, c.pos);
    if (!std::isfinite(area))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote geometry");
    if (area == 0)
        return;
    if (area < 0) {
        std::swap(b, c);
        area = -area;
    }
    const auto bound = [](double v, unsigned limit) {
        return static_cast<unsigned>(std::clamp(v, 0., double(limit)));
    };
    const auto left = bound(std::floor(std::min({a.pos.x, b.pos.x, c.pos.x})), out.width);
    const auto right = bound(std::ceil(std::max({a.pos.x, b.pos.x, c.pos.x})), out.width);
    const auto top = bound(std::floor(std::min({a.pos.y, b.pos.y, c.pos.y})), out.height);
    const auto bottom = bound(std::ceil(std::max({a.pos.y, b.pos.y, c.pos.y})), out.height);
    work += std::uint64_t(right - left) * (bottom - top);
    if (work > 128ull * 1024 * 1024)
        throw PsbError(PsbErrorCode::limit, "E-mote pixel coverage budget exceeded");
    const bool ab = top_left(a.pos, b.pos), bc = top_left(b.pos, c.pos), ca = top_left(c.pos, a.pos);
    std::array<ColorBytes,3> colors;
    BlendStyle colored;
    const BlendStyle* style=&d.blend;
    if constexpr (gradient) {
        const auto at=[&](const Vertex& vertex) {
            return grid_color(*d.corner_colors,d.grid,
                              unsigned(std::lround(vertex.u*d.grid.x)),unsigned(std::lround(vertex.v*d.grid.y)));
        };
        colors={at(a),at(b),at(c)};
        colored=d.blend;
        style=&colored;
    }
    for (unsigned y = top; y < bottom; ++y)
        for (unsigned x = left; x < right; ++x) {
            Point p{x + .5, y + .5};
            const double wa = edge(b.pos, c.pos, p), wb = edge(c.pos, a.pos, p),
                         wc = edge(a.pos, b.pos, p);
            if (wa < 0 || (!bc && wa == 0) || wb < 0 || (!ca && wb == 0) || wc < 0 || (!ab && wc == 0))
                continue;
            const double u = std::clamp((wa * a.u + wb * b.u + wc * c.u) / area, 0., 1.);
            const double v = std::clamp((wa * a.v + wb * b.v + wc * c.v) / area, 0., 1.);
            const auto tx =
                d.icon->left + std::min(d.icon->width - 1, static_cast<unsigned>(u * d.icon->width));
            const auto ty =
                d.icon->top + std::min(d.icon->height - 1, static_cast<unsigned>(v * d.icon->height));
            const auto* src = d.tex->rgba.data() + 4 * (std::size_t(ty) * d.tex->width + tx);
            const auto index = std::size_t(y) * out.width + x;
            double opacity = d.transform.opacity;
            for (const auto clip : d.clips)
                opacity *= masks.at(clip).at(index) / 255.;
            auto* target = out.data + std::size_t(y) * out.row_bytes + 4 * x;
            if constexpr (gradient) {
                for (unsigned channel=0;channel<4;++channel) {
                    const double value=wa*colors[0][channel]+wb*colors[1][channel]+wc*colors[2][channel];
                    const double units=std::round((value/area)*4096.);
                    colored.gain[channel]=d.blend.gain[channel]*units/(255.*4096.);
                }
            }
            if (spatial) {
                const auto alpha = d.smoothing ? linear_sample(d, u, v)[3] : src[3];
                spatial->blend(target, x, y, coverage_alpha(*style, alpha, opacity));
            } else if(d.smoothing) {
                const auto filtered=linear_sample(d,u,v);
                if(mask) {
                    auto& coverage=(*mask)[index];
                    coverage=static_cast<unsigned char>(std::round(coverage+(255-coverage)*coverage_alpha(*style,filtered[3],opacity)));
                } else blend_texel(*style,target,filtered.data(),opacity);
            } else if (mask) {
                auto& coverage = (*mask)[index];
                coverage = static_cast<unsigned char>(
                    std::round(coverage + (255 - coverage) * coverage_alpha(*style, src[3], opacity)));
            } else
                blend_texel(*style, target, src, opacity);
        }
}

#ifdef SERICA_PSB_X64_ROW_RASTER
struct PreparedTriangle {
    const Draw* draw = nullptr;
    Vertex a{}, b{}, c{};
    double area = 0;
    unsigned left = 0, right = 0, top = 0, bottom = 0;
    bool ab = false, bc = false, ca = false;
};

// The scalar path above also draws stencil coverage. Prepare the identical
// winding, sample rules and *full*, clipped bounding-box charge before any
// worker can write a color pixel.
PreparedTriangle prepare_color_triangle(const Draw& d, MutableRgbaPixels out,
                                        Vertex a, Vertex b, Vertex c, std::uint64_t& work) {
    double area = edge(a.pos, b.pos, c.pos);
    if (!std::isfinite(area))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote geometry");
    if (area == 0)
        return {};
    if (area < 0) {
        std::swap(b, c);
        area = -area;
    }
    const auto bound = [](double v, unsigned limit) {
        return static_cast<unsigned>(std::clamp(v, 0., double(limit)));
    };
    const auto left = bound(std::floor(std::min({a.pos.x, b.pos.x, c.pos.x})), out.width);
    const auto right = bound(std::ceil(std::max({a.pos.x, b.pos.x, c.pos.x})), out.width);
    const auto top = bound(std::floor(std::min({a.pos.y, b.pos.y, c.pos.y})), out.height);
    const auto bottom = bound(std::ceil(std::max({a.pos.y, b.pos.y, c.pos.y})), out.height);
    work += std::uint64_t(right - left) * (bottom - top);
    if (work > 128ull * 1024 * 1024)
        throw PsbError(PsbErrorCode::limit, "E-mote pixel coverage budget exceeded");
    const bool ab = top_left(a.pos, b.pos), bc = top_left(b.pos, c.pos), ca = top_left(c.pos, a.pos);
    if (left == right || top == bottom) return {};
    return {&d, a, b, c, area, left, right, top, bottom, ab, bc, ca};
}
void draw_triangle_rows(const PreparedTriangle& tr, MutableRgbaPixels out,
                        unsigned y_begin, unsigned y_end,
                        const std::vector<std::vector<unsigned char>>& masks) {
    const auto& d = *tr.draw;
    const auto& a = tr.a;
    const auto& b = tr.b;
    const auto& c = tr.c;
    const double area = tr.area;
    const bool ab = tr.ab, bc = tr.bc, ca = tr.ca;
    const auto top = std::max(y_begin, tr.top), bottom = std::min(y_end, tr.bottom);
    for (unsigned y = top; y < bottom; ++y)
        for (unsigned x = tr.left; x < tr.right; ++x) {
            Point p{x + .5, y + .5};
            const double wa = edge(b.pos, c.pos, p), wb = edge(c.pos, a.pos, p),
                         wc = edge(a.pos, b.pos, p);
            if (wa < 0 || (!bc && wa == 0) || wb < 0 || (!ca && wb == 0) || wc < 0 || (!ab && wc == 0))
                continue;
            const double u = std::clamp((wa * a.u + wb * b.u + wc * c.u) / area, 0., 1.);
            const double v = std::clamp((wa * a.v + wb * b.v + wc * c.v) / area, 0., 1.);
            const auto tx =
                d.icon->left + std::min(d.icon->width - 1, static_cast<unsigned>(u * d.icon->width));
            const auto ty =
                d.icon->top + std::min(d.icon->height - 1, static_cast<unsigned>(v * d.icon->height));
            const auto* src = d.tex->rgba.data() + 4 * (std::size_t(ty) * d.tex->width + tx);
            const auto index = std::size_t(y) * out.width + x;
            double opacity = d.transform.opacity;
            for (const auto clip : d.clips)
                opacity *= masks.at(clip).at(index) / 255.;
            if(d.smoothing) {
                const auto filtered=linear_sample(d,u,v);
                blend_texel(d.blend,out.data+std::size_t(y)*out.row_bytes+4*x,filtered.data(),opacity);
            } else blend_texel(d.blend, out.data + std::size_t(y) * out.row_bytes + 4 * x, src, opacity);
        }
}

bool draw_color_rows(const Scene& scene, const Transform& viewport, MutableRgbaPixels pixels,
                     const std::vector<std::vector<unsigned char>>& masks, std::uint64_t work) {
    static const unsigned workers = std::min(4u, std::thread::hardware_concurrency());
    if (workers < 2 || pixels.height < workers || std::size_t(pixels.width) * pixels.height < 256u * 1024)
        return false;
    constexpr std::size_t maximum_triangles = (16u * 1024 * 1024) / sizeof(PreparedTriangle);
    std::size_t count = 0;
    for (const auto& d : scene.draws) {
        count += 2 * d.grid.x * d.grid.y;
        if (count > maximum_triangles) return false;
    }
    if (!count) return false;

    std::fenv_t environment;
    const auto csr = _mm_getcsr();
    unsigned short x87_control = 0;
    __asm__ __volatile__("fnstcw %0" : "=m"(x87_control));
    // Enabled FP traps are observable on the calling thread. Preserve its
    // original scalar path there. Preserve SSE FTZ/DAZ explicitly on MinGW.
    if ((x87_control & 0x3f) != 0x3f || (csr & 0x1f80) != 0x1f80 || std::fegetenv(&environment))
        return false;
    std::vector<PreparedTriangle> triangles;
    std::vector<std::int64_t> weights;
    try {
        triangles.reserve(count);
        weights.resize(pixels.height + 1);
    } catch (const std::bad_alloc&) {
        return false;
    }
    for (const auto& d : scene.draws) {
        const auto accept = [&](Vertex a, Vertex b, Vertex c) {
            auto tr = prepare_color_triangle(d, pixels, a, b, c, work);
            if (!tr.draw) return;
            weights[tr.top] += tr.right - tr.left;
            weights[tr.bottom] -= tr.right - tr.left;
            triangles.push_back(tr);
        };
        visit_grid(d,viewport,[](const Vertex&){},accept);
    }
    if (triangles.empty()) return true;
    std::int64_t row_cost = 0, total = 0;
    for (unsigned y = 0; y < pixels.height; ++y) {
        row_cost += weights[y];
        total += row_cost;
        weights[y] = total;
    }
    if (total < 256 * 1024) {
        for (const auto& tr : triangles)
            draw_triangle_rows(tr, pixels, tr.top, tr.bottom, masks);
        return true;
    }
    std::array<unsigned,5> bounds{};
    bounds[workers] = pixels.height;
    for (unsigned i = 1; i < workers; ++i) {
        const auto at = std::lower_bound(weights.begin(), weights.end() - 1, total * i / workers);
        const auto y = static_cast<unsigned>(at - weights.begin()) + 1;
        bounds[i] = std::clamp(y, bounds[i-1] + 1, pixels.height - (workers - i));
    }
    // Every blend and mask lookup in this backend reads only (x,y). Each
    // pixel sees every draw/triangle in exactly the stable serial order.
    const auto band = [&](unsigned n) {
        for (const auto& tr : triangles)
            if (tr.top < bounds[n+1] && tr.bottom > bounds[n])
                draw_triangle_rows(tr, pixels, bounds[n], bounds[n+1], masks);
    };
    std::array<std::thread,3> threads;
    std::array<std::exception_ptr,4> errors{};
    std::array<int,4> flags{};
    unsigned launched = 0;
    for (unsigned n = 1; n < workers; ++n) {
        try {
            threads[launched] = std::thread([&, n] {
                try {
                    if (std::fesetenv(&environment))
                        throw std::runtime_error("E-mote worker cannot inherit the floating-point environment");
                    _mm_setcsr(csr);
                    band(n);
                    flags[n] = std::fetestexcept(FE_ALL_EXCEPT);
                } catch (...) {
                    errors[n] = std::current_exception();
                }
            });
            ++launched;
        } catch (const std::system_error&) {
            break;
        } catch (const std::bad_alloc&) {
            break;
        }
    }
    try {
        band(0);
        // A failed thread launch leaves the remaining bands entirely untouched.
        for (unsigned i = launched + 1; i < workers; ++i) band(i);
    } catch (...) {
        errors[0] = std::current_exception();
    }
    for (unsigned i = 0; i < launched; ++i) threads[i].join();
    for (unsigned i = 0; i < workers; ++i)
        if (errors[i]) std::rethrow_exception(errors[i]);
    int raised = 0;
    for (unsigned i = 1; i <= launched; ++i) raised |= flags[i];
    if (raised) std::feraiseexcept(raised);
    return true;
}
#endif

} // namespace
bool has_base_motion(const PsbModel& model) {
    const auto& primary = model.primary_archive();
    return find_motion(model, nullptr, primary.base_chara, primary.base_motion).value != nullptr;
}
VariableRanges motion_variable_ranges(const PsbModel& model, const Pose& pose) {
    VariableRanges ranges;
    const auto add = [&](const PsbValue& record, const char* key) {
        const auto* name = record.find(key);
        if (!name || name->kind != Kind::string) return;
        const float begin = static_cast<float>(number(record.find("rangeBegin")));
        const float end = static_cast<float>(number(record.find("rangeEnd")));
        const auto limit = std::numeric_limits<float>::max();
        auto& bounds = ranges.try_emplace(std::string(name->string.c_str()), std::array{limit, -limit}).first->second;
        const float low = end < begin ? end : begin;
        const float high = begin < end ? end : begin;
        if (low < bounds[0]) bounds[0] = low;
        if (bounds[1] < high) bounds[1] = high;
    };
    visit_pose_layers(model, pose, [&](const PsbValue& motion) {
        if (const auto* parameters = motion.find("parameter"))
            for (const auto& parameter : parameters->array) add(parameter, "id");
    }, [&](const PsbValue& layer, const Sample&, float) {
        const auto* mesh = layer.find("meshCombinator");
        if (!mesh || !number(layer.find("meshTransform"))) return;
        if (const auto* list = mesh->find("combinatorList"))
            for (const auto& op : list->array)
                if (const auto* binding = op.find("variable")) add(*binding, "key");
    });
    return ranges;
}

void MotionFrameState::evaluate(const PsbModel& model, const Pose& pose, const Pose* previous, bool force) {
    const bool same_variables = previous && previous->variables == pose.variables;
    force = force || !previous || previous->x != pose.x || previous->y != pose.y ||
        previous->scale != pose.scale || previous->rot != pose.rot || previous->mesh_ratio != pose.mesh_ratio ||
        previous->grayscale != pose.grayscale || previous->color != pose.color;
    if (same_variables && !force) {
        modified_ = ground_correction_;
        return;
    }
    next_samples_.clear();
    bool modified = false, ground = false;
    constexpr float epsilon = 0x1p-23f;
    visit_pose_layers(model, pose, [](const PsbValue&) {}, [&](const PsbValue& layer, const Sample& sample, float fraction) {
        const auto index = next_samples_.size();
        const auto* old = index < samples_.size() && samples_[index].layer == &layer ? &samples_[index] : nullptr;
        const bool corrected = sample.a && bool_field(layer.find("groundCorrection"));
        ground = ground || corrected;
        const bool mesh_changed = previous && !same_variables && number(layer.find("meshTransform")) == 1 &&
            mesh_samples_changed(layer, previous->variables, pose.variables);
        const bool selection_changed = !old || old->first != sample.a || old->next != sample.b;
        const bool rebuild = force || corrected || mesh_changed || selection_changed;
        const bool fraction_changed = old && std::abs(old->fraction - fraction) >= epsilon;
        modified = modified || mesh_changed || (sample.a && (rebuild || fraction_changed)) ||
            (old && old->first && !sample.a);
        // BuildFrameParam updates the near-zero fraction even when it reuses
        // the frame. The interpolated branch keeps the last applied fraction.
        if (old && fraction >= epsilon && !rebuild && !fraction_changed)
            fraction = old->fraction;
        next_samples_.push_back({&layer, sample.a, sample.b, fraction});
    });
    ground_correction_ = ground;
    modified_ = modified || next_samples_.size() < samples_.size();
    samples_.swap(next_samples_);
}

PointShapes point_shapes(const PsbModel& model, const Pose& pose) {
    PointShapes shapes;
    Scene scene(model, pose, &shapes);
    scene.build();
    if (bool_field(model.primary_archive().metadata.find("mirror")))
        for (auto& item : shapes) item.second[0] = -item.second[0];
    return shapes;
}
PointShapes point_shapes(const PsbModel& model, const Pose& pose,
                         const std::vector<std::string>& labels) {
    PointShapes shapes;
    Scene scene(model, pose, &shapes, &labels);
    scene.build();
    if (bool_field(model.primary_archive().metadata.find("mirror")))
        for (auto& item : shapes) item.second[0] = -item.second[0];
    return shapes;
}
static void composite_impl(const PsbModel& model, const Pose& pose, MutableRgbaPixels pixels, bool parallel) {
    if (!pixels.width || !pixels.height || !pixels.data || pixels.width > 8192 || pixels.height > 8192 ||
        pixels.row_bytes < std::size_t(pixels.width) * 4 ||
        pixels.row_bytes > pixels.size / pixels.height)
        throw PsbError(PsbErrorCode::invalid, "invalid E-mote output rows");
    const auto& primary = model.primary_archive();
    for (unsigned y = 0; y < pixels.height; ++y)
        for (unsigned x = 0; x < pixels.width; ++x)
            std::copy(primary.clear_color.begin(), primary.clear_color.end(),
                      pixels.data + y * pixels.row_bytes + 4 * x);
    Scene scene(model, pose);
    const auto base=canvas_transform(primary,pose,pixels.width,pixels.height);
    scene.build();
    // CPU drawing owns temporary decoded copies of the atlases it samples.
    std::map<const PsbTexture*, PsbTexture> decoded;
    for (auto& draw : scene.draws) {
        const auto& texture = *draw.tex;
        (void)psb_texture_rgba_bytes(texture);
        if (texture.bc3.empty()) continue;
        auto [it, inserted] = decoded.try_emplace(&texture);
        if (inserted) {
            it->second.width = texture.width;
            it->second.height = texture.height;
            it->second.rgba = decode_psb_bc3(texture.width, texture.height, texture.bc3);
        }
        draw.tex = &it->second;
    }
    std::vector<std::vector<unsigned char>> masks(scene.masks.size());
    std::uint64_t work=0;
    const auto draw=[&](const Draw& d,std::vector<unsigned char>* mask, const SpatialCapture* spatial = nullptr) {
        visit_grid(d,base,[](const Vertex&){},[&](Vertex a,Vertex b,Vertex c) {
            if (d.corner_colors) triangle<true>(d,pixels,a,b,c,work,masks,mask,spatial);
            else triangle<false>(d,pixels,a,b,c,work,masks,mask,spatial);
        });
    };
    visit_masks(scene,pixels.width,pixels.height,
        [&](std::size_t id){masks[id].assign(std::size_t(pixels.width)*pixels.height,0);},
        [&](std::size_t id,std::size_t index){draw(scene.draws[index],&masks[id]);},
        [](std::size_t){});
    std::stable_sort(scene.draws.begin(),scene.draws.end(),color_z_less);
#ifdef SERICA_PSB_X64_ROW_RASTER
    if (parallel && std::none_of(scene.draws.begin(), scene.draws.end(),
            [](const Draw& d) { return d.corner_colors || spatial_mode(d.blend.mode); }) &&
        draw_color_rows(scene, base, pixels, masks, work)) return;
#else
    (void)parallel;
#endif
    std::size_t pass_count = 0;
    for (const auto& d : scene.draws) {
        if (!spatial_mode(d.blend.mode)) {
            draw(d, nullptr);
            continue;
        }
        constexpr float far = std::numeric_limits<float>::infinity();
        std::array<float, 4> bounds{far, far, -far, -far};
        visit_grid(d, base, [&](const Vertex& v) {
            const auto x = static_cast<float>(v.pos.x), y = static_cast<float>(v.pos.y);
            bounds = {std::min(bounds[0], x), std::min(bounds[1], y),
                      std::max(bounds[2], x), std::max(bounds[3], y)};
        }, [](const Vertex&, const Vertex&, const Vertex&) {});
        const auto passes = prepare_spatial_passes(d.blend.mode, d.blend_parameter, bounds, pixels.width, pixels.height);
        pass_count += passes.size();
        if (pass_count > maximum_spatial_passes)
            throw PsbError(PsbErrorCode::limit, "E-mote frame exceeds its spatial pass budget");
        for (const auto& pass : passes) {
            work += std::uint64_t(pass.right - pass.left) * (pass.bottom - pass.top);
            if (work > 128ull * 1024 * 1024)
                throw PsbError(PsbErrorCode::limit, "E-mote spatial capture budget exceeded");
            const SpatialCapture spatial(pass, pixels);
            draw(d, nullptr, &spatial);
        }
    }
}
void composite(const PsbModel& model, const Pose& pose, MutableRgbaPixels pixels) {
    composite_impl(model, pose, pixels, true);
}
void composite_serial(const PsbModel& model, const Pose& pose, MutableRgbaPixels pixels) {
    composite_impl(model, pose, pixels, false);
}
namespace {
constexpr std::uint64_t gpu_coverage_limit = 128ull * 1024 * 1024;
constexpr std::size_t gpu_plan_limit = 64u * 1024 * 1024;

void charge_plan(std::size_t& bytes, std::size_t count, std::size_t element) {
    if (count > (gpu_plan_limit - bytes) / element)
        throw PsbError(PsbErrorCode::limit, "E-mote GPU frame plan exceeds its metadata budget");
    bytes += count * element;
}

std::uint64_t gpu_triangle_work(Point a,Point b,Point c,
                                unsigned width, unsigned height) {
    const double area = edge(a,b,c);
    if (!std::isfinite(area))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote GPU triangle area");
    if (!area) return 0;
    const auto bound = [](double value, unsigned limit) {
        return static_cast<unsigned>(std::clamp(value, 0., double(limit)));
    };
    const auto left = bound(std::floor(std::min({a.x,b.x,c.x})),width);
    const auto right = bound(std::ceil(std::max({a.x,b.x,c.x})),width);
    const auto top = bound(std::floor(std::min({a.y,b.y,c.y})),height);
    const auto bottom = bound(std::ceil(std::max({a.y,b.y,c.y})),height);
    return std::uint64_t(right-left) * (bottom-top);
}

// Integer cell bounds are monotone. Round each vertex once and retain its
// original floating point position for the orientation/degeneracy test.
struct CoverageVertex {
    Point position;
    unsigned left,right,top,bottom;
};
CoverageVertex coverage_vertex(Point p,unsigned width,unsigned height) {
    const auto x=std::clamp(p.x,0.,double(width));
    const auto y=std::clamp(p.y,0.,double(height));
    return {p,static_cast<unsigned>(std::floor(x)),static_cast<unsigned>(std::ceil(x)),
            static_cast<unsigned>(std::floor(y)),static_cast<unsigned>(std::ceil(y))};
}
std::uint64_t gpu_triangle_work(const CoverageVertex& a,const CoverageVertex& b,const CoverageVertex& c) {
    const double area=edge(a.position,b.position,c.position);
    if (!std::isfinite(area))
        throw PsbError(PsbErrorCode::invalid,"non-finite E-mote GPU triangle area");
    if (!area) return 0;
    const auto left=std::min({a.left,b.left,c.left}),right=std::max({a.right,b.right,c.right});
    const auto top=std::min({a.top,b.top,c.top}),bottom=std::max({a.bottom,b.bottom,c.bottom});
    return std::uint64_t(right-left)*(bottom-top);
}

} // namespace

#include "psb_grid_cache.inc"
static GpuFramePlan prepare_gpu_frame_impl(std::shared_ptr<const PsbModel> model,const Pose& pose,
                                           unsigned width,unsigned height,GridCacheState* cache) {
    if (!model || !width || !height || width > 8192 || height > 8192)
        throw PsbError(PsbErrorCode::invalid, "invalid E-mote GPU model or canvas");
    const auto finite = [](double value) { return std::isfinite(value); };
    const auto& primary = model->primary_archive();
    if (!finite(primary.screen.origin_x) || !finite(primary.screen.origin_y)
        || !finite(pose.x) || !finite(pose.y) || !finite(pose.scale) || !finite(pose.rot)
        || !finite(pose.mesh_ratio) || !finite(pose.grayscale)
        || !std::all_of(pose.color.begin(),pose.color.end(),finite)
        || !std::all_of(pose.variables.begin(),pose.variables.end(),
            [&](const auto& item){return finite(item.second);}))
        throw PsbError(PsbErrorCode::invalid, "non-finite E-mote GPU pose");

    Scene scene(*model,pose);
    scene.build();
    GpuFramePlan plan;
    plan.model=std::move(model); plan.width=width; plan.height=height;
    plan.clear=primary.clear_color; plan.smoothing=pose.smoothing;
    plan.mask_count=static_cast<std::uint32_t>(scene.masks.size());

    // All counts in the Scene are already bounded by the ordinary evaluator.
    // Charge both the returned plan and explicit scratch arrays before allocation.
    std::size_t bytes=sizeof(GpuFramePlan);
    const auto count=scene.draws.size();
    using AtlasIndex=std::pair<const PsbTexture*,std::uint32_t>;
    charge_plan(bytes,count,sizeof(GpuMesh)+sizeof(AtlasIndex)+sizeof(std::uint64_t)+sizeof(std::uint32_t));
    charge_plan(bytes,plan.mask_count,sizeof(std::uint8_t));
    std::size_t op_bound=count+2*scene.masks.size();
    for(const auto& members:scene.masks)op_bound+=members.size();
    charge_plan(bytes,op_bound,sizeof(GpuOp));
    for(const auto& d:scene.draws) {
        charge_plan(bytes,d.grid.point_count(),sizeof(GpuVertex));
        if (d.corner_colors) charge_plan(bytes,d.grid.point_count(),sizeof(ColorBytes));
        charge_plan(bytes,d.clips.size(),sizeof(std::uint32_t));
        if (!finite(d.transform.z) || !finite(d.transform.opacity) || !finite(d.blend.grayscale)
            || !std::all_of(d.blend.gain.begin(),d.blend.gain.end(),finite))
            throw PsbError(PsbErrorCode::invalid, "non-finite E-mote GPU material");
    }

    // Index only referenced atlases. Number them in stable model key order;
    // the pointer lookup exists only while building this pinned-model plan.
    std::vector<AtlasIndex> sheets;
    sheets.reserve(count);
    for(const auto& d:scene.draws)sheets.emplace_back(d.tex,0);
    const auto pointer_less=std::less<const PsbTexture*>{};
    std::sort(sheets.begin(),sheets.end(),[&](const auto& a,const auto& b){return pointer_less(a.first,b.first);});
    sheets.erase(std::unique(sheets.begin(),sheets.end(),[](const auto& a,const auto& b){return a.first==b.first;}),sheets.end());
    const auto find_sheet=[&](const PsbTexture* ptr) {
        return std::lower_bound(sheets.begin(),sheets.end(),ptr,
            [&](const AtlasIndex& item,const PsbTexture* key){return pointer_less(item.first,key);});
    };
    charge_plan(bytes,sheets.size(),sizeof(decltype(plan.atlases)::value_type));
    plan.atlases.reserve(sheets.size());
    const auto add_atlases = [&](const std::shared_ptr<const PsbModel>& archive) {
        for (const auto& item : archive->sources) {
            const auto* texture = &item.second.texture;
            const auto found = find_sheet(texture);
            if (found == sheets.end() || found->first != texture ||
                (found->second < plan.atlases.size() && plan.atlases[found->second].get() == texture))
                continue;
            (void)psb_texture_rgba_bytes(*texture);
            found->second = static_cast<std::uint32_t>(plan.atlases.size());
            plan.atlases.emplace_back(archive, texture);
        }
    };
    if (plan.model->archives.empty()) add_atlases(plan.model);
    else for (const auto& archive : plan.model->archives) add_atlases(archive);
    if(plan.atlases.size()!=sheets.size())
        throw PsbError(PsbErrorCode::invalid, "E-mote GPU mesh references an unowned atlas");

    std::vector<std::uint32_t> color_order(count);
    std::vector<std::uint64_t> mesh_work(count);
    // Per-vertex floor/ceil can set FE_INEXACT even for vertices used only
    // by degenerate triangles. Keep that optimization gated independently
    // from the weight cache, which records its own floating-point flags.
    const bool round_vertices=FrameFloatEnvironment::observe().masked && std::fetestexcept(FE_INEXACT);
    std::size_t spatial_pass_count = 0;
    const auto viewport=canvas_transform(primary,pose,width,height);
    plan.meshes.reserve(count);
    for(std::size_t index=0;index<count;++index) {
        color_order[index]=static_cast<std::uint32_t>(index);
        const auto& d=scene.draws[index];
        auto& mesh=plan.meshes.emplace_back();
        mesh.atlas=find_sheet(d.tex)->second;
        mesh.left=d.icon->left;mesh.top=d.icon->top;mesh.width=d.icon->width;mesh.height=d.icon->height;
        mesh.grid=d.grid;
        mesh.blend_mode=d.blend.mode;mesh.gain=d.blend.gain;
        mesh.grayscale=d.blend.grayscale;mesh.opacity=d.transform.opacity;
        mesh.clips.assign(d.clips.begin(),d.clips.end());
        mesh.vertices.reserve(d.grid.point_count());
        if (d.corner_colors) {
            mesh.vertex_colors.reserve(d.grid.point_count());
            for (unsigned y=0;y<=d.grid.y;++y)
                for (unsigned x=0;x<=d.grid.x;++x)
                    mesh.vertex_colors.push_back(grid_color(*d.corner_colors,d.grid,x,y));
        }
        constexpr float far = std::numeric_limits<float>::infinity();
        std::array<float, 4> bounds{far, far, -far, -far};
        const bool spatial = spatial_mode(d.blend.mode);
        const auto append_vertex=[&](const Vertex& v) {
            if(!finite(v.pos.x) || !finite(v.pos.y))
                throw PsbError(PsbErrorCode::invalid,"non-finite E-mote GPU vertex");
            mesh.vertices.push_back({v.pos.x,v.pos.y,v.u,v.v});
            if (spatial) {
                const auto x = static_cast<float>(v.pos.x), y = static_cast<float>(v.pos.y);
                bounds = {std::min(bounds[0], x), std::min(bounds[1], y),
                          std::max(bounds[2], x), std::max(bounds[3], y)};
            }
        };
        auto* slot=cache ? cache->select(index,d) : nullptr;
        if (round_vertices) {
            visit_gpu_grid(d,viewport,slot,[&](const Vertex& v) {
                append_vertex(v);
                return coverage_vertex(v.pos,width,height);
            },[&](const CoverageVertex& a,const CoverageVertex& b,const CoverageVertex& c) {
                mesh_work[index]+=gpu_triangle_work(a,b,c);
            });
        } else {
            visit_gpu_grid(d,viewport,slot,[&](const Vertex& v) {
                append_vertex(v);
                return v;
            },[&](const Vertex& a,const Vertex& b,const Vertex& c) {
                mesh_work[index]+=gpu_triangle_work(a.pos,b.pos,c.pos,width,height);
            });
        }
        if (spatial) {
            mesh.spatial_passes = prepare_spatial_passes(d.blend.mode, d.blend_parameter, bounds, width, height);
            spatial_pass_count += mesh.spatial_passes.size();
            if (spatial_pass_count > maximum_spatial_passes)
                throw PsbError(PsbErrorCode::limit, "E-mote frame exceeds its spatial pass budget");
            charge_plan(bytes, mesh.spatial_passes.size(), sizeof(SpatialPass));
        }
    }

    plan.ops.reserve(op_bound);
    const auto draw=[&](GpuOp::Kind kind,std::uint32_t mask,std::uint32_t mesh) {
        auto work=mesh_work.at(mesh);
        if (kind == GpuOp::Kind::draw_color && spatial_mode(plan.meshes[mesh].blend_mode)) {
            const auto& passes = plan.meshes[mesh].spatial_passes;
            work *= passes.size();
            for (const auto& pass : passes)
                work += std::uint64_t(pass.right - pass.left) * (pass.bottom - pass.top);
        }
        if(work>gpu_coverage_limit-plan.coverage_work)
            throw PsbError(PsbErrorCode::limit,"E-mote pixel coverage budget exceeded");
        plan.coverage_work+=work;
        plan.ops.push_back({kind,mask,mesh});
    };
    visit_masks(scene,width,height,
        [&](std::size_t id){plan.ops.push_back({GpuOp::Kind::clear_mask,static_cast<std::uint32_t>(id),0});},
        [&](std::size_t id,std::size_t mesh){draw(GpuOp::Kind::draw_mask,static_cast<std::uint32_t>(id),static_cast<std::uint32_t>(mesh));},
        [&](std::size_t id){plan.ops.push_back({GpuOp::Kind::end_mask,static_cast<std::uint32_t>(id),0});});
    std::sort(color_order.begin(),color_order.end(),[&](auto a,auto b) {
        return color_z_less(scene.draws[a],scene.draws[b]);
    });
    for(const auto id:color_order)draw(GpuOp::Kind::draw_color,0,id);
    return plan;
}
GpuFramePlan prepare_gpu_frame(std::shared_ptr<const PsbModel> model,const Pose& pose,
                               unsigned width,unsigned height) {
    return prepare_gpu_frame_impl(std::move(model),pose,width,height,nullptr);
}
GpuFramePlan prepare_cached_gpu_frame(std::shared_ptr<const PsbModel> model,const Pose& pose,
                                      unsigned width,unsigned height,GpuGridCache& cache) {
    if (!cache.state_) {
        try { cache.state_=std::make_unique<GridCacheState>(); }
        catch (const std::bad_alloc&) {}
    }
    return prepare_gpu_frame_impl(std::move(model),pose,width,height,cache.state_.get());
}

namespace {
struct PointPathCompiler {
    const PsbModel& model;
    const std::vector<std::string>& labels;
    PointPath path;
    std::vector<const PsbValue*> ancestors;
    std::unordered_set<const PsbValue*> active;

    bool point_layer(const PsbValue& layer) const {
        const double type = number(layer.find("type"));
        if (type != 1 && type != 5) return false;
        if (number(layer.find("shape")) != 0) return false;
        const auto label = string_field(layer, "label");
        return !label.empty() &&
            std::binary_search(labels.begin(), labels.end(), label, std::less<>{});
    }

    bool motion(MotionRef ref, int depth) {
        if (!ref.value || depth > 96) return false;
        if (!active.insert(ref.value).second) return false;
        bool relevant = false;
        const auto* layers = ref.value->find("layer");
        if (layers && layers->kind == Kind::array)
            for (const auto& layer : layers->array)
                relevant |= layer_node(layer, *ref.archive, depth + 1);
        active.erase(ref.value);
        return relevant;
    }

    bool layer_node(const PsbValue& layer, const PsbModel& archive, int depth) {
        if (depth > 96) return false;
        ancestors.push_back(&layer);
        bool relevant = point_layer(layer);
        if (const auto* children = layer.find("children");
            children && children->kind == Kind::array)
            for (const auto& child : children->array)
                relevant |= layer_node(child, archive, depth + 1);
        if (number(layer.find("type")) == 3) {
            if (const auto* frames = layer.find("frameList");
                frames && frames->kind == Kind::array) {
                for (const auto& key : frames->array) {
                    const auto* content = key.find("content");
                    if (!content || content->kind != Kind::object) continue;
                    const auto src = string_field(*content, "src");
                    const auto icon = string_field(*content, "icon");
                    relevant |= motion(find_motion(model, &archive, src, icon), depth + 1);
                }
            }
        }
        if (relevant)
            for (const auto* ancestor : ancestors) path.layers.insert(ancestor);
        ancestors.pop_back();
        return relevant;
    }
};
} // namespace

PointPath compile_point_paths(const PsbModel& model, const std::vector<std::string>& labels) {
    PointPathCompiler compiler{model, labels};
    const auto& primary = model.primary_archive();
    compiler.motion(find_motion(model, nullptr, primary.base_chara, primary.base_motion), 0);
    return std::move(compiler.path);
}

PointShapes point_shapes(const PsbModel& model, const Pose& pose, const PointPath& path) {
    PointShapes shapes;
    Scene scene(model, pose, &shapes, nullptr, &path);
    scene.build();
    if (bool_field(model.primary_archive().metadata.find("mirror")))
        for (auto& item : shapes) item.second[0] = -item.second[0];
    return shapes;
}

} // namespace serica::psb
