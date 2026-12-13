// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_state.hpp"
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
namespace serica::psb {
namespace state {
PsbValue number(double value) {
    if(!std::isfinite(value)) throw std::invalid_argument("nonfinite PSB state");
    PsbValue out;out.kind=PsbValue::Kind::real;out.real=value;return out;
}
PsbValue text(std::string value) {PsbValue out;out.kind=PsbValue::Kind::string;out.string=std::move(value);return out;}
PsbValue list(){PsbValue out;out.kind=PsbValue::Kind::array;return out;}
PsbValue object(){PsbValue out;out.kind=PsbValue::Kind::object;return out;}
const PsbValue& field(const PsbValue& object,std::string_view key) {
    if(object.kind!=PsbValue::Kind::object)throw std::invalid_argument("PSB state requires object");
    const auto* value=object.find(key);if(!value)throw std::invalid_argument("PSB state missing field");return *value;
}
float finite(const PsbValue& value) {
    const double number=value.kind==PsbValue::Kind::integer ? double(value.integer)
        :value.kind==PsbValue::Kind::real ? value.real : std::numeric_limits<double>::quiet_NaN();
    if(!std::isfinite(number)||std::abs(number)>std::numeric_limits<float>::max())
        throw std::invalid_argument("invalid finite PSB state scalar");
    return float(number);
}
unsigned integer(const PsbValue& value,unsigned maximum) {
    const double n=value.kind==PsbValue::Kind::integer ? double(value.integer)
        :value.kind==PsbValue::Kind::real ? value.real : std::numeric_limits<double>::quiet_NaN();
    if(!std::isfinite(n)||n<0||n>double(maximum)||std::trunc(n)!=n)throw std::invalid_argument("invalid PSB state integer");
    return static_cast<unsigned>(n);
}
bool flag(const PsbValue& value) {return integer(value,1)!=0;}
}
namespace {
constexpr std::size_t max_bytes=8u<<20,max_nodes=262144,max_items=65536,max_depth=64;
using Kind=PsbValue::Kind;
void invalid(){throw std::invalid_argument("invalid or oversized Bridge PSB state");}
struct Writer {
    std::string output="SERICAP1";std::size_t nodes=0;
    void bytes(const void* source,std::size_t count) {
        if(count>max_bytes-output.size())invalid();
        output.append(static_cast<const char*>(source),count);
    }
    void u64(std::uint64_t value,unsigned count=8) {
        for(unsigned i=0;i<count;++i){const char c=char(value>>(i*8));bytes(&c,1);}
    }
    void text(std::string_view value){u64(value.size(),4);bytes(value.data(),value.size());}
    void value(const PsbValue& v,std::size_t depth=0) {
        if(depth>max_depth||++nodes>max_nodes)invalid();
        const char type=char(v.kind);bytes(&type,1);
        switch(v.kind) {
        case Kind::null:break;
        case Kind::boolean:u64(v.boolean,1);break;
        case Kind::integer:u64(static_cast<std::uint64_t>(v.integer));break;
        case Kind::real:{if(!std::isfinite(v.real))invalid();std::uint64_t bits;std::memcpy(&bits,&v.real,8);u64(bits);break;}
        case Kind::string:text(v.string);break;
        case Kind::array:
            if(v.array.size()>max_items)invalid();
            u64(v.array.size(),4);for(const auto& item:v.array)value(item,depth+1);break;
        case Kind::object:
            if(v.object.size()>max_items)invalid();
            u64(v.object.size(),4);for(const auto& item:v.object){text(item.first);value(item.second,depth+1);}break;
        default:invalid();
        }
    }
};
struct Reader {
    std::string_view input;
    std::size_t pos=8;
    // Charge declared children before reserving a container. Counting only
    // visited values would allow many nested, still-empty maximum-size arrays
    // to reserve their storage against the same unconsumed bytes.
    std::size_t remaining_nodes=max_nodes-1;
    std::size_t required_bytes=1; // Unread type tags and object key length fields.
    std::size_t available() const { return input.size()-pos-required_bytes; }
    std::size_t children(unsigned minimum_wire_bytes) {
        const auto count=u64(4);
        if(count>max_items || count>remaining_nodes || count>available()/minimum_wire_bytes)
            invalid();
        remaining_nodes-=static_cast<std::size_t>(count);
        required_bytes+=static_cast<std::size_t>(count)*minimum_wire_bytes;
        return static_cast<std::size_t>(count);
    }
    std::uint64_t u64(unsigned n=8) {
        if(n>available())invalid();
        std::uint64_t out=0;for(unsigned i=0;i<n;++i)out|=std::uint64_t(static_cast<unsigned char>(input[pos++]))<<(8*i);return out;
    }
    std::string text() {
        const auto count=u64(4);if(count>available())invalid();
        std::string out(input.substr(pos,count));pos+=count;return out;
    }
    PsbValue value(std::size_t depth=0) {
        if(depth>max_depth)invalid();
        --required_bytes;
        PsbValue out;out.kind=static_cast<Kind>(u64(1));
        switch(out.kind) {
        case Kind::null:break;
        case Kind::boolean:{const auto v=u64(1);if(v>1)invalid();out.boolean=v!=0;break;}
        case Kind::integer:{const auto bits=u64();std::memcpy(&out.integer,&bits,8);break;}
        case Kind::real:{const auto bits=u64();std::memcpy(&out.real,&bits,8);if(!std::isfinite(out.real))invalid();break;}
        case Kind::string:out.string=text();break;
        case Kind::array:{
            const auto count=children(1);
            out.array.reserve(count);
            for(std::size_t i=0;i<count;++i)out.array.push_back(value(depth+1));
            break;
        }
        case Kind::object:{
            const auto count=children(5);
            for(std::size_t i=0;i<count;++i){
                required_bytes-=4;
                auto key=text();
                if(out.object.find(key)!=out.object.end())invalid();
                out.object.emplace(std::move(key),value(depth+1));
            }
            break;
        }
        default:invalid();
        }
        return out;
    }
};
PsbValue values(const std::array<float,4>& a) {
    auto out=state::list();for(float x:a)out.array.push_back(state::number(x));return out;
}
std::array<float,4> values(const PsbValue& a) {
    if(a.kind!=Kind::array||a.array.size()!=4)invalid();
    std::array<float,4> out;for(unsigned i=0;i<4;++i)out[i]=state::finite(a.array[i]);return out;
}
}
std::string encode_state(const PsbValue& value){Writer writer;writer.value(value);return writer.output;}
PsbValue decode_state(std::string_view bytes) {
    if(bytes.size()<9||bytes.size()>max_bytes||bytes.substr(0,8)!="SERICAP1")invalid();
    Reader reader{bytes};auto result=reader.value();if(reader.pos!=bytes.size())invalid();return result;
}
PsbValue transition_state(const EmoteTransitionController& control) {
    const auto& s=control.state();auto out=state::object();auto& o=out.object;
    o["dimension"]=state::number(s.dimension);o["state"]=state::number(s.state);
    o["current"]=values(s.current);o["start"]=values(s.start);o["target"]=values(s.target);
    o["progress"]=state::number(s.progress);o["inverse"]=state::number(s.inverse_duration);o["exponent"]=state::number(s.exponent);
    auto queue=state::list();
    for(const auto& c:control.commands()){auto v=state::object();v.object["target"]=values(c.target);v.object["duration"]=state::number(c.duration);v.object["exponent"]=state::number(c.exponent);queue.array.push_back(std::move(v));}
    o["queue"]=std::move(queue);return out;
}
EmoteTransitionController transition_from_state(const PsbValue& v) {
    using namespace state;
    EmoteTransitionState s;s.dimension=integer(field(v,"dimension"),4);s.state=integer(field(v,"state"),1);
    s.current=values(field(v,"current"));s.start=values(field(v,"start"));s.target=values(field(v,"target"));
    s.progress=finite(field(v,"progress"));s.inverse_duration=finite(field(v,"inverse"));s.exponent=finite(field(v,"exponent"));
    if(s.dimension==0 || (s.state && (s.progress<0 || s.progress>=1
            || s.inverse_duration<=0 || s.exponent<=0)))
        invalid();
    EmoteTransitionController result(s,[](float base,float power){return std::pow(base,power);});
    const auto& queue=field(v,"queue");if(queue.kind!=Kind::array||queue.array.size()>1024)invalid();
    for(const auto& c:queue.array) {
        EmoteTransitionCommand command{values(field(c,"target")),finite(field(c,"duration")),finite(field(c,"exponent"))};
        if(command.duration<=0 || command.exponent<=0)invalid();
        result.queue_command(command);
    }
    return result;
}
}

