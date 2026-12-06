// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "psb_state.hpp"
#include <array>
namespace serica::psb::solver_state {
inline void require(bool passed) {
    if (!passed) throw PsbError(PsbErrorCode::invalid, "invalid E-mote solver snapshot");
}
inline void array(const PsbValue& v, std::size_t length) {
    require(v.kind == PsbValue::Kind::array && v.array.size() == length);
}
template<std::size_t N>
PsbValue pack(const std::array<float,N>& values) {
    auto v=state::list();
    for (float x: values) v.array.push_back(state::number(x));
    return v;
}
template<std::size_t N>
std::array<float,N> unpack(const PsbValue& v) {
    array(v,N);
    std::array<float,N> values{};
    for(std::size_t i=0;i<N;++i) values[i]=state::finite(v.array[i]);
    return values;
}
}

