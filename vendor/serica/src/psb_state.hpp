// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_document.hpp"
#include "serica/emote_transition.hpp"
namespace serica::psb {
std::string encode_state(const PsbValue&);
PsbValue decode_state(std::string_view);
PsbValue transition_state(const EmoteTransitionController&);
EmoteTransitionController transition_from_state(const PsbValue&);
namespace state {
PsbValue number(double); PsbValue text(std::string);
PsbValue list(); PsbValue object();
const PsbValue& field(const PsbValue&,std::string_view);
float finite(const PsbValue&);
unsigned integer(const PsbValue&,unsigned maximum=0xffffffffu);
bool flag(const PsbValue&);
}
}
