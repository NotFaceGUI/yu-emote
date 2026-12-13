// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_physics.hpp"
#include "emote_easing.hpp"
#include "psb_wind.hpp"
#include "psb_solver_state.hpp"
#include "serica/emote_transition.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <variant>

namespace serica::psb {
namespace {
using Kind = PsbValue::Kind;
using Point = std::array<float, 2>;
using Vec = std::array<float, 3>;
constexpr float max_step = 1.1f;
constexpr float time_epsilon = std::numeric_limits<float>::epsilon();
constexpr float two_pi = 0x1.921fb6p+2f;
constexpr std::size_t max_controls = 1024;
constexpr unsigned max_steps = 4096;

float finite(float v) {
    if (!std::isfinite(v)) throw PsbError(PsbErrorCode::invalid, "non-finite E-mote physics value");
    return v;
}
const PsbValue& field(const PsbValue& item, std::string_view key) {
    const auto* v = item.find(key);
    if (!v) throw PsbError(PsbErrorCode::invalid, "missing E-mote physics parameter");
    return *v;
}
float number(const PsbValue& v) {
    if (v.kind == Kind::integer) return static_cast<float>(v.integer);
    if (v.kind == Kind::real) return finite(static_cast<float>(v.real));
    throw PsbError(PsbErrorCode::invalid, "E-mote physics value must be numeric");
}
float scalar(const PsbValue& item, std::string_view key) { return number(field(item,key)); }
const std::string& name(const PsbValue& record, std::string_view key) {
    const auto& v = field(record,key);
    if (v.kind != Kind::string)
        throw PsbError(PsbErrorCode::invalid, "E-mote physics binding must be a name");
    return v.string;
}
Vec vec(const PsbValue& item) { return {scalar(item,"x"), scalar(item,"y"), scalar(item,"z")}; }
bool enabled(const PsbValue& record) {
    const auto* v = record.find("enabled");
    if (!v) return false;
    return v->kind == Kind::boolean ? v->boolean : number(*v) != 0;
}
template<typename Read>
auto pair_field(const PsbValue& item, std::string_view key, Read read) {
    const auto& a = field(item,key);
    if (a.kind != Kind::array || a.array.size() != 2)
        throw PsbError(PsbErrorCode::invalid, "E-mote pendulum parameter requires two segments");
    return std::array{read(a.array[0]),read(a.array[1])};
}
float collect(float v) {
    // EPUtil::epCollectValue, Rev3294. The source scalars and both
    // multiplications are binary32. The native atanf is a separate call.
    constexpr float k = 0x1.41b2f8p-5f;
    return std::atan((finite(v) * 1.15f) * k) / k;
}
struct Bust {
    float gravity, spring, friction, sx, sy, offset;
    Vec position, velocity;
    std::array<float, 3> integrate(Vec origin, float dt, float scale, Point ground, const Wind&) {
        for (unsigned i=0;i<3;++i) {
            velocity[i] += (origin[i]-position[i])*(spring*dt);
            if (i < 2) velocity[i] += ground[i] * (gravity * dt);
            velocity[i] -= velocity[i]*(friction*dt);
            position[i] = finite(position[i]+velocity[i]*dt);
        }
        return {collect((position[0]-origin[0])*scale*sx),
                collect(((position[1]-origin[1])*scale-offset)*sy), 0};
    }
};
struct Pendulum {
    float gravity, fx, fy, elasticity, bounce;
    unsigned vertical_segment;
    Point length, sx, sy;
    float bend_speed, bend_volume, offset, phase, amplitude;
    std::array<Vec,2> rest, position, velocity;
    std::array<float,3> integrate(Vec origin, float dt, float scale, Point ground, const Wind& wind) {
        Vec previous = origin;
        Vec rest_point = origin;
        std::array<float, 2> horizontal{};
        float vertical = 0;
        for (unsigned i=0;i<2;++i) {
            Vec& p = position[i];
            Vec& v = velocity[i];
            // The unrotated default ground from ecgGrounds points down (+Y).
            rest_point[1] += length[i];
            rest[i] = rest_point;
            const Vec delta{previous[0]-p[0], previous[1]-p[1], previous[2]-p[2]};
            const float squared = finite(delta[0]*delta[0]+delta[1]*delta[1]+delta[2]*delta[2]);
            if (squared > length[i]*length[i]) {
                const float distance = std::sqrt(squared);
                if (distance > 0.015625f) {
                    Vec normal = delta;
                    const float inverse_length = 1.f / distance;
                    for (float& component : normal) component *= inverse_length;
                    const float over = distance-length[i];
                    if (i==0) {
                        const float impulse = over*elasticity*dt;
                        for (unsigned c=0;c<3;++c) v[c] += normal[c]*impulse;
                    } else {
                        for (unsigned c=0;c<3;++c) p[c] += normal[c]*over;
                        const float dot = normal[0]*v[0]+normal[1]*v[1]+normal[2]*v[2];
                        const float impulse = dot*(-bounce)*dt;
                        for (unsigned c=0;c<3;++c) v[c] += normal[c]*impulse;
                    }
                }
            }
            v[0] += ground[0] * (gravity * dt);
            v[1] += ground[1] * (gravity * dt);
            // ProcessPend samples the knot's X before damping/integration.
            // Its wind contribution is a velocity impulse, independent of dt.
            if (wind.active()) v[0] += wind.at(p[0]);
            v[0] -= (v[0]*fx)*dt;
            v[1] -= (v[1]*fy)*dt;
            for (unsigned c=0;c<3;++c) p[c] = finite(p[c]+v[c]*dt);
            horizontal[i] = collect((p[0]-rest[i][0])*sx[i]*scale);
            if (i==vertical_segment)
                vertical = collect((offset-(rest[i][1]-p[1]))*sy[i]*scale);
            previous = p;
        }
        amplitude = std::abs(vertical)>28.f ? std::min(amplitude+dt*0.03125f,1.f)
                                            : std::max(amplitude-dt*0.03125f,0.f);
        phase = std::fmod(phase+(amplitude*bend_speed)*dt,two_pi);
        const float flutter = std::sin(phase)*amplitude*bend_volume;
        // ProgressPendControl writes the tip to var_lr and the middle to var_lrm.
        return {finite(horizontal[1]+flutter),finite(horizontal[0]-flutter),vertical};
    }
};

enum class Group { bust, hair, parts };
constexpr std::array<std::string_view, 3> group_names{"bust","hair","parts"};
auto force_channel() {
    EmoteTransitionState state;
    state.dimension = 2;
    return EmoteTransitionController(state, [](float base, float power) { return std::pow(base,power); });
}
struct Binding {
    Group kind;
    std::string point;
    std::array<std::string,3> names;
};
struct Control {
    std::variant<Bust,Pendulum> solver;
    Vec origin;
    Point anchor{}, previous_target{};
    bool first = true;
    std::array<float,3> sample(Point target, float frames, float scale, Point ground, const Wind& wind) {
        if (first) {
            first = false;
            anchor = {origin[0]-target[0],origin[1]-target[1]};
        } else {
            origin[0] = finite(anchor[0]+target[0]);
            origin[1] = finite(anchor[1]+target[1]);
        }
        return std::visit([&](auto& s){return s.integrate(origin,frames,scale,ground,wind);},solver);
    }
    std::array<float,3> advance(Point target, float frames, float scale, Point ground, const Wind& wind) {
        std::array<float,3> result{};
        if (first) {
            result = sample(target,0,scale,ground,wind);
        } else {
            float elapsed = 0;
            do {
                const float step = std::min(frames-elapsed,max_step);
                elapsed += step;
                const float rate = elapsed/frames;
                const Point between{previous_target[0]*(1-rate)+target[0]*rate,
                                    previous_target[1]*(1-rate)+target[1]*rate};
                result = sample(between,step,scale,ground,wind);
            } while (elapsed < frames-time_epsilon);
        }
        previous_target=target;
        if (std::all_of(result.begin(),result.end(),[](float v){return std::abs(v)<=0.01f;}))
            result={};
        return result;
    }
};
Bust read_bust(const PsbValue& item,const PsbValue& state) {
    return {scalar(item,"gravity"),scalar(item,"spring"),scalar(item,"friction"),
            scalar(item,"scale_x"),scalar(item,"scale_y"),scalar(state,"ofs"),
            vec(field(state,"p")),vec(field(state,"pv"))};
}
Pendulum read_pend(const PsbValue& item,const PsbValue& state) {
    const float ud=scalar(item,"ud_eft");
    if (ud!=0 && ud!=1) throw PsbError(PsbErrorCode::invalid,"invalid E-mote vertical segment");
    auto lengths=pair_field(item,"length",number);
    if (lengths[0]<0 || lengths[1]<0)
        throw PsbError(PsbErrorCode::invalid,"negative E-mote pendulum length");
    return {scalar(item,"gravity"),scalar(item,"friction_x"),scalar(item,"friction_y"),
            scalar(item,"b_rate"),scalar(item,"v_bound"),unsigned(ud),lengths,
            pair_field(item,"scale_x",number),pair_field(item,"scale_y",number),
            scalar(item,"bend_spd"),scalar(item,"bend_vol"),scalar(state,"ofs"),
            scalar(state,"bendR"),scalar(state,"bendS"),pair_field(state,"bp",vec),
            pair_field(state,"p",vec),pair_field(state,"pv",vec)};
}
}
struct Physics::Impl {
    float base_scale=1.f;
    Wind wind;
    std::array<std::optional<EmoteTransitionController>, 3> forces{};
    std::array<Point, 3> offsets{};
    std::vector<Binding> bindings;
    std::vector<Control> controls;
    std::vector<Control> loaded;
    PhysicsValues output;
    void add(const PsbValue& metadata,std::string_view key,Group group) {
        const auto* list=metadata.find(key);
        if (!list || list->kind==Kind::null) return;
        if (list->kind!=Kind::array || list->array.size()>max_controls)
            throw PsbError(PsbErrorCode::invalid,"invalid E-mote physics control list");
        for (const auto& record:list->array) {
            if (!enabled(record)) continue;
            if (controls.size()==max_controls)
                throw PsbError(PsbErrorCode::limit,"E-mote physics control budget exceeded");
            const auto& state=field(record,"param");
            Binding binding{group,name(record,"baseLayer"),{name(record,"var_lr"),name(record,"var_ud"),{}}};
            Control control;
            control.origin=vec(field(state,"op"));
            if (group==Group::bust) control.solver=read_bust(record,state);
            else {
                binding.names={name(record,"var_lr"),name(record,"var_lrm"),name(record,"var_ud")};
                control.solver=read_pend(record,state);
            }
            bindings.push_back(std::move(binding));
            controls.push_back(std::move(control));
        }
    }
};
Physics::Physics(const PsbValue& metadata) : impl_(std::make_unique<Impl>()) {
    impl_->add(metadata,"bustControl",Group::bust);
    impl_->add(metadata,"hairControl",Group::hair);
    impl_->add(metadata,"partsControl",Group::parts);
    impl_->loaded = impl_->controls;
    if (const auto* scale=metadata.find("scale")) {
        const float factor=number(*scale);
        if (!empty() && factor==0) throw PsbError(PsbErrorCode::invalid,"zero E-mote model physics scale");
        impl_->base_scale=factor;
    }
}
Physics::~Physics()=default;
Physics::Physics(Physics&&) noexcept = default;
Physics& Physics::operator=(Physics&&) noexcept = default;
Physics::Physics(const Physics& other):impl_(std::make_unique<Impl>(*other.impl_)) {}
Physics& Physics::operator=(const Physics& other) {
    if(this!=&other) impl_=std::make_unique<Impl>(*other.impl_);
    return *this;
}
bool Physics::empty() const noexcept { return impl_->controls.empty(); }
const PhysicsValues& Physics::variables() const noexcept { return impl_->output; }
std::vector<std::string> Physics::point_labels() const {
    std::vector<std::string> labels;
    labels.reserve(impl_->bindings.size());
    for (const auto& binding : impl_->bindings) labels.push_back(binding.point);
    std::sort(labels.begin(), labels.end());
    labels.erase(std::unique(labels.begin(), labels.end()), labels.end());
    return labels;
}
void Physics::reset() {
    PhysicsValues zero;
    for (const auto& binding : impl_->bindings) {
        const std::size_t count = binding.kind == Group::bust ? 2 : 3;
        for (std::size_t i=0; i<count; ++i) zero[binding.names[i]]=0.f;
    }
    for (auto& force : impl_->forces) if (force) force->skip();
    impl_->offsets = {};
    impl_->controls=impl_->loaded;
    impl_->output.swap(zero);
}
void Physics::start_wind(float start, float goal, float speed, float low, float high) {
    impl_->wind.start(start,goal,speed,low,high,impl_->base_scale);
}
void Physics::stop_wind() noexcept { impl_->wind.stop(); }

void Physics::assign_controls(const Physics& source) {
    impl_->wind.assign_configuration(source.impl_->wind, impl_->base_scale);
    for (std::size_t i = 0; i < impl_->forces.size(); ++i) {
        if (source.impl_->forces[i]) impl_->forces[i] = source.impl_->forces[i];
        else if (impl_->forces[i]) impl_->forces[i] = force_channel();
    }
    // Solver knots, accumulated force offsets and their graph belong to this model.
}

void Physics::set_outer_force(std::string_view group, float x, float y, float duration, float easing, bool append) {
    const auto it = std::find(group_names.begin(),group_names.end(),group);
    if (it == group_names.end()) return;
    finite(easing);
    const float exponent = duration > 0 ? detail::controller_exponent(easing) : 1.0f;
    const EmoteTransitionCommand command{{finite(x),finite(y)},finite(duration),exponent};
    auto& receiver=impl_->forces[static_cast<std::size_t>(it-group_names.begin())];
    if (!receiver) receiver.emplace(force_channel());
    receiver->set_command(command,append);
}
Point Physics::outer_force(std::string_view group) const noexcept {
    const auto it = std::find(group_names.begin(),group_names.end(),group);
    if (it == group_names.end()) return {};
    const auto& receiver=impl_->forces[static_cast<std::size_t>(it-group_names.begin())];
    if (!receiver) return {};
    const auto& pair = receiver->state().current;
    return {pair[0],pair[1]};
}

void Physics::advance(float frames,const PhysicsPoints& points,float player_x,float player_y,
                      float hair_scale,float bust_scale,float player_scale,
                      float parts_scale,float rotation,float outer_rotation) {
    if (finite(frames)<0 || frames>max_steps*max_step)
        throw PsbError(PsbErrorCode::limit,"E-mote physics step budget exceeded");
    if (frames == 0) { impl_->output.clear(); return; }
    finite(player_x);finite(player_y);finite(hair_scale);finite(bust_scale);finite(parts_scale);
    const float angle = finite(finite(rotation) + finite(outer_rotation));
    const Point ground{std::sin(angle),std::cos(angle)};
    const float sn = std::sin(rotation), cs = std::cos(rotation);
    const bool rotate_point = std::abs(outer_rotation) > 0x1p-23f;
    const float outer_sin = rotate_point ? std::sin(outer_rotation) : 0.f;
    const float outer_cos = rotate_point ? std::cos(outer_rotation) : 1.f;
    // Advance the native force *velocity* once for the whole physics delta.
    // Per-knot substeps below interpolate between old/new accumulated targets.
    auto forces = impl_->forces;
    auto offsets = impl_->offsets;
    for (std::size_t i=0;i<forces.size();++i) {
        if (!forces[i]) continue;
        Point velocity{};
        forces[i]->process(frames,velocity.data(),velocity.size());
        for (unsigned axis=0;axis<2;++axis)
            offsets[i][axis] = finite(offsets[i][axis] + velocity[axis]*frames);
    }
    auto wind = impl_->wind;
    wind.advance(frames);
    auto controls=impl_->controls;
    PhysicsValues output;
    if (!controls.empty() && (controls.front().first || frames>time_epsilon)) {
        const float inverse_scale=finite(1.f/(impl_->base_scale*finite(player_scale)));
        for (std::size_t i=0;i<controls.size();++i) {
            const auto& binding=impl_->bindings[i];
            auto target = offsets[static_cast<std::size_t>(binding.kind)];
            if (const auto it=points.find(binding.point);it!=points.end()) {
                const Point point = it->second;
                const float x=point[0]*(player_scale*cs)-point[1]*(player_scale*sn);
                const float y=point[0]*(player_scale*sn)+point[1]*(player_scale*cs);
                float world_x = x + player_x, world_y = y + player_y;
                if (rotate_point) {
                    const float dx = world_x - player_x, dy = world_y - player_y;
                    world_x = player_x + (outer_cos * dx - outer_sin * dy);
                    world_y = player_y + (outer_sin * dx + outer_cos * dy);
                }
                target[0] = finite(world_x*inverse_scale + target[0]);
                target[1] = finite(world_y*inverse_scale + target[1]);
            }
            const float scale=binding.kind==Group::bust ? bust_scale : binding.kind==Group::hair ? hair_scale : parts_scale;
            const auto values=controls[i].advance(target,frames,scale,ground,wind);
            const std::size_t count=binding.kind==Group::bust ? 2 : 3;
            for (std::size_t k=0;k<count;++k) output[binding.names[k]]=values[k];
        }
    }
    impl_->forces.swap(forces); impl_->offsets = offsets; impl_->wind = wind;
    impl_->controls.swap(controls);
    impl_->output.swap(output);
}
namespace {
PsbValue knot_vectors(const std::array<Vec,2>& v) {
    auto rows=state::list();
    for(const auto& knot:v) rows.array.push_back(solver_state::pack(knot));
    return rows;
}
std::array<Vec,2> read_knots(const PsbValue& v) {
    solver_state::array(v,2);
    return {solver_state::unpack<3>(v.array[0]),solver_state::unpack<3>(v.array[1])};
}
}
PsbValue Physics::state() const {
    auto root=state::object(), controls=state::list(), forces=state::list(), output=state::object();
    root.object["wind"]=impl_->wind.state();
    for(std::size_t i=0;i<impl_->forces.size();++i) {
        auto row=state::object();
        row.object["offset"]=solver_state::pack(impl_->offsets[i]);
        if(impl_->forces[i]) row.object["channel"]=transition_state(*impl_->forces[i]);
        forces.array.push_back(std::move(row));
    }
    for(std::size_t i=0;i<impl_->controls.size();++i) {
        const auto& c=impl_->controls[i];
        const auto& binding=impl_->bindings[i];
        auto row=state::object();
        row.object["group"]=state::number(static_cast<unsigned>(binding.kind));
        row.object["point"]=state::text(binding.point);
        row.object["first"]=state::number(c.first?1:0);
        row.object["origin"]=solver_state::pack(c.origin);
        row.object["anchor"]=solver_state::pack(c.anchor);
        row.object["previous"]=solver_state::pack(c.previous_target);
        if(const auto* b=std::get_if<Bust>(&c.solver)) {
            row.object["position"]=solver_state::pack(b->position);
            row.object["velocity"]=solver_state::pack(b->velocity);
        } else {
            const auto& pend=std::get<Pendulum>(c.solver);
            row.object["position"]=knot_vectors(pend.position);
            row.object["velocity"]=knot_vectors(pend.velocity);
            row.object["rest"]=knot_vectors(pend.rest);
            row.object["flutter"]=solver_state::pack<2>({pend.phase,pend.amplitude});
        }
        controls.array.push_back(std::move(row));
    }
    for(const auto& v:impl_->output) output.object.emplace(v.first,state::number(v.second));
    root.object["controls"]=std::move(controls);
    root.object["forces"]=std::move(forces);
    root.object["output"]=std::move(output);
    return root;
}
void Physics::restore(const PsbValue& root) {
    using solver_state::require;
    auto next=std::make_unique<Impl>(*impl_);
    next->wind.restore(state::field(root,"wind"), next->base_scale);
    const auto& forces=state::field(root,"forces");solver_state::array(forces,next->forces.size());
    for(std::size_t i=0;i<next->forces.size();++i) {
        const auto& row=forces.array[i];
        next->offsets[i]=solver_state::unpack<2>(state::field(row,"offset"));
        next->forces[i].reset();
        if(const auto* channel=row.find("channel")) {
            auto restored=transition_from_state(*channel);
            require(restored.state().dimension==2);
            next->forces[i].emplace(std::move(restored));
        } else require(next->offsets[i][0]==0 && next->offsets[i][1]==0);
    }
    const auto& controls=state::field(root,"controls");
    solver_state::array(controls,next->controls.size());
    next->controls=next->loaded;
    std::set<std::string,std::less<>> allowed;
    for(std::size_t i=0;i<next->controls.size();++i) {
        auto& c=next->controls[i];const auto& row=controls.array[i];
        const auto& binding=next->bindings[i];
        const auto& point=state::field(row,"point");
        require(state::integer(state::field(row,"group"),2)==static_cast<unsigned>(binding.kind)
                && point.kind==Kind::string && point.string==binding.point);
        const auto count=binding.kind==Group::bust ? 2u : 3u;
        for(unsigned j=0;j<count;++j) allowed.insert(binding.names[j]);
        c.first=state::integer(state::field(row,"first"),1)!=0;
        c.origin=solver_state::unpack<3>(state::field(row,"origin"));
        c.anchor=solver_state::unpack<2>(state::field(row,"anchor"));
        c.previous_target=solver_state::unpack<2>(state::field(row,"previous"));
        if(auto* b=std::get_if<Bust>(&c.solver)) {
            b->position=solver_state::unpack<3>(state::field(row,"position"));
            b->velocity=solver_state::unpack<3>(state::field(row,"velocity"));
        } else {
            auto& pend=std::get<Pendulum>(c.solver);
            pend.position=read_knots(state::field(row,"position"));
            pend.velocity=read_knots(state::field(row,"velocity"));
            pend.rest=read_knots(state::field(row,"rest"));
            const auto flutter=solver_state::unpack<2>(state::field(row,"flutter"));
            pend.phase=flutter[0];pend.amplitude=flutter[1];
        }
    }
    next->output.clear();
    const auto& output=state::field(root,"output");
    require(output.kind==Kind::object && output.object.size()<=allowed.size());
    for(const auto& v:output.object) {
        require(allowed.count(v.first)!=0);
        next->output.emplace(v.first,state::finite(v.second));
    }
    impl_.swap(next);
}
} // namespace serica::psb
