// SPDX-License-Identifier: GPL-3.0-or-later
#include "psb_mdf.hpp"
#include "serica/psb_document.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace serica::psb {
namespace {
[[noreturn]] void invalid(const char* message) { throw PsbError(PsbErrorCode::invalid, message); }
[[noreturn]] void over_limit() { throw PsbError(PsbErrorCode::limit, "MDF exceeds output budget"); }

class Bits {
public:
    Bits(const std::uint8_t* begin, const std::uint8_t* end) : at_(begin), end_(end) {}
    unsigned take(unsigned count) {
        while (available_ < count) {
            if (at_ == end_) invalid("truncated MDF deflate stream");
            word_ |= std::uint32_t(*at_++) << available_;
            available_ += 8;
        }
        const unsigned result = word_ & ((1u << count) - 1);
        word_ >>= count;
        available_ -= count;
        return result;
    }
    void align() { word_ = 0; available_ = 0; }
    bool at_end() const { return at_ == end_; }
    const std::uint8_t* bytes(unsigned count) {
        if (count > static_cast<std::size_t>(end_ - at_)) invalid("truncated MDF stored block");
        const auto* first = at_;
        at_ += count;
        return first;
    }
private:
    const std::uint8_t* at_;
    const std::uint8_t* end_;
    std::uint32_t word_ = 0;
    unsigned available_ = 0;
};

enum class Alphabet { lengths, literals, distances };

// RFC 1951 canonical codes. Symbols are stored by code length and then symbol
// number. Incomplete one-bit data trees may occur for a single used symbol.
class Huffman {
public:
    Huffman(const std::uint8_t* lengths, unsigned size, Alphabet kind) {
        for (unsigned i = 0; i < size; ++i) {
            if (lengths[i]) { ++count_[lengths[i]]; deepest_ = std::max(deepest_, unsigned(lengths[i])); }
        }
        if (!deepest_ && kind == Alphabet::distances) return;
        int spare = 1;
        unsigned start = 0;
        std::array<unsigned,16> next{};
        for (unsigned n = 1; n <= 15; ++n) {
            spare = spare * 2 - int(count_[n]);
            if (spare < 0) invalid("oversubscribed MDF code tree");
            next[n] = start;
            start += count_[n];
        }
        if (spare && (kind == Alphabet::lengths || deepest_ != 1)) invalid("incomplete MDF code tree");
        for (unsigned i = 0; i < size; ++i)
            if (lengths[i]) symbols_[next[lengths[i]]++] = static_cast<std::uint16_t>(i);
    }
    unsigned decode(Bits& bits) const {
        unsigned code = 0, first = 0, offset = 0;
        for (unsigned n = 1; n <= deepest_; ++n) {
            code = (code << 1) | bits.take(1);
            if (code >= first && code - first < count_[n]) return symbols_[offset + code - first];
            offset += count_[n];
            first = (first + count_[n]) << 1;
        }
        invalid("invalid MDF Huffman symbol");
    }
private:
    std::array<unsigned,16> count_{};
    std::array<std::uint16_t,288> symbols_{};
    unsigned deepest_ = 0;
};

struct Trees { Huffman literals, distances; };

const Trees& fixed_trees() {
    static const Trees result = [] {
        std::array<std::uint8_t,288> lit{};
        std::fill_n(lit.begin(),144,8);
        std::fill_n(lit.begin()+144,112,9);
        std::fill_n(lit.begin()+256,24,7);
        std::fill_n(lit.begin()+280,8,8);
        std::array<std::uint8_t,32> dist{};
        dist.fill(5);
        return Trees{{lit.data(),288,Alphabet::literals},{dist.data(),32,Alphabet::distances}};
    }();
    return result;
}

Trees dynamic_trees(Bits& bits) {
    const unsigned nl = bits.take(5) + 257;
    const unsigned nd = bits.take(5) + 1;
    const unsigned nc = bits.take(4) + 4;
    if (nl > 286) invalid("reserved MDF literal alphabet size");
    constexpr std::array<unsigned,19> order{16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    std::array<std::uint8_t,19> lengths{};
    for (unsigned i = 0; i < nc; ++i) lengths[order[i]] = static_cast<std::uint8_t>(bits.take(3));
    Huffman alphabet(lengths.data(),19,Alphabet::lengths);
    std::array<std::uint8_t,318> codes{};
    for (unsigned i = 0; i < nl + nd;) {
        unsigned value = alphabet.decode(bits);
        unsigned run = 1;
        if (value == 16) {
            if (!i) invalid("MDF repeat has no previous length");
            value = codes[i-1];
            run = bits.take(2) + 3;
        } else if (value == 17 || value == 18) {
            run = value == 17 ? bits.take(3) + 3 : bits.take(7) + 11;
            value = 0;
        }
        if (run > nl + nd - i) invalid("MDF code repeat exceeds alphabet");
        std::fill_n(codes.begin()+i,run,static_cast<std::uint8_t>(value));
        i += run;
    }
    if (!codes[256]) invalid("missing MDF end-of-block code");
    return {{codes.data(),nl,Alphabet::literals},{codes.data()+nl,nd,Alphabet::distances}};
}

class Output {
public:
    Output(std::size_t expected, std::size_t limit) : expected_(expected), limit_(limit) {}
    void fit(std::size_t n) {
        if (n > limit_ - bytes.size()) over_limit();
        if (n > expected_ - bytes.size()) invalid("MDF exceeds declared size");
        const auto need = bytes.size() + n;
        if (need > bytes.capacity()) {
            const auto capacity = bytes.capacity();
            const auto growth = std::min(expected_ - capacity, std::max<std::size_t>(4096,capacity));
            bytes.reserve(std::max(need, capacity + growth));
        }
    }
    std::vector<std::uint8_t> bytes;
private:
    std::size_t expected_, limit_;
};

void compressed(Bits& bits, Output& out, const Trees& codes, unsigned window) {
    constexpr std::array<unsigned,29> length_base{3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
                                                  35,43,51,59,67,83,99,115,131,163,195,227,258};
    constexpr std::array<unsigned,29> length_extra{0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    for (;;) {
        const unsigned symbol = codes.literals.decode(bits);
        if (symbol < 256) {
            out.fit(1);
            out.bytes.push_back(static_cast<std::uint8_t>(symbol));
            continue;
        }
        if (symbol == 256) return;
        if (symbol > 285) invalid("reserved MDF length");
        const unsigned n = length_base[symbol-257] + bits.take(length_extra[symbol-257]);
        const unsigned ds = codes.distances.decode(bits);
        if (ds > 29) invalid("reserved MDF distance");
        const unsigned extra = ds < 4 ? 0 : (ds / 2 - 1);
        const unsigned base = ds < 4 ? ds + 1 : ((2u + (ds & 1u)) << extra) + 1;
        const auto distance = base + bits.take(extra);
        if (distance > window || distance > out.bytes.size()) invalid("MDF distance exceeds available window");
        out.fit(n);
        const auto from = out.bytes.size() - distance;
        for (unsigned i = 0; i < n; ++i) out.bytes.push_back(out.bytes[from+i]);
    }
}

std::uint32_t adler(const std::vector<std::uint8_t>& bytes) {
    std::uint32_t a = 1, b = 0;
    for (std::size_t i = 0; i < bytes.size();) {
        const auto end = i + std::min<std::size_t>(5552, bytes.size() - i);
        for (; i < end; ++i) { a += bytes[i]; b += a; }
        a %= 65521u;
        b %= 65521u;
    }
    return (b << 16) | a;
}
} // namespace

std::vector<std::uint8_t> inflate_mdf(const std::vector<std::uint8_t>& input, std::size_t limit) {
    if (input.size() < 15) invalid("truncated MDF wrapper");
    const auto* p = input.data();
    const auto expected = std::uint32_t(p[4]) | (std::uint32_t(p[5]) << 8) |
                          (std::uint32_t(p[6]) << 16) | (std::uint32_t(p[7]) << 24);
    if (expected > limit) over_limit();
    const unsigned cmf = p[8], flg = p[9];
    if ((cmf & 15) != 8 || (cmf >> 4) > 7 || ((cmf << 8) + flg) % 31)
        invalid("invalid MDF zlib header");
    if (flg & 32) throw PsbError(PsbErrorCode::unsupported, "MDF requires a preset dictionary");
    const auto* trailer = p + input.size() - 4;
    Bits bits(p+10,trailer);
    Output out(expected,limit);
    bool final = false;
    while (!final) {
        final = bits.take(1) != 0;
        const unsigned type = bits.take(2);
        if (type == 0) {
            bits.align();
            const unsigned n = bits.take(16);
            if ((bits.take(16) ^ n) != 0xffffu) invalid("invalid MDF stored block length");
            out.fit(n);
            const auto* first = bits.bytes(n);
            out.bytes.insert(out.bytes.end(),first,first+n);
        } else if (type == 1) {
            compressed(bits,out,fixed_trees(),1u << ((cmf >> 4) + 8));
        } else if (type == 2) {
            compressed(bits,out,dynamic_trees(bits),1u << ((cmf >> 4) + 8));
        } else {
            invalid("reserved MDF block type");
        }
    }
    const auto checksum = (std::uint32_t(trailer[0]) << 24) | (std::uint32_t(trailer[1]) << 16) |
                          (std::uint32_t(trailer[2]) << 8) | trailer[3];
    if (!bits.at_end() || out.bytes.size() != expected || checksum != adler(out.bytes))
        invalid("MDF length, trailing bytes or Adler-32 mismatch");
    return std::move(out.bytes);
}
} // namespace serica::psb
