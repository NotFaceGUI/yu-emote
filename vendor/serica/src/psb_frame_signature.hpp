// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "psb_compositor.hpp"
#include <cfenv>
#include <cstdint>
#include <cstring>
#include <utility>
#if (defined(__SSE2__) && (defined(__x86_64__) || defined(__i386__))) || \
    (defined(_MSC_VER) && (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)))
#include <xmmintrin.h>
#endif

namespace serica::psb {
struct FrameFloatEnvironment {
    unsigned sse_control = 0, x87_control = 0, flags = 0;
    bool masked = false;
    std::uint64_t arm_control = 0;
    static FrameFloatEnvironment x86(unsigned csr, unsigned control, unsigned status) noexcept {
        FrameFloatEnvironment out;
        out.x87_control = control;
        out.sse_control = csr & 0xffc0u; // DAZ, masks, rounding, FTZ.
        out.flags = ((csr & 0x3fu) << 6) | (status & 0x3fu);
        out.masked = (control & 0x3fu) == 0x3fu && (csr & 0x1f80u) == 0x1f80u;
        return out;
    }
    static FrameFloatEnvironment arm64(std::uint64_t fpcr,std::uint64_t fpsr) noexcept {
        FrameFloatEnvironment out;
        constexpr std::uint64_t trap_enables=(0x1fu<<8)|(1u<<15); // IOE..IXE and IDE
        constexpr std::uint64_t sticky=(1u<<27)|(1u<<7)|0x1fu; // QC, IDC, IOC..IXC
        out.arm_control=fpcr;
        out.flags=static_cast<unsigned>(fpsr&sticky);
        out.masked=(fpcr&trap_enables)==0 && (fpsr&~sticky)==0;
        return out;
    }
    static FrameFloatEnvironment observe() noexcept {
        FrameFloatEnvironment result;
#if defined(_MSC_VER) && defined(_M_X64)
        // MSVC's x64 scalar arithmetic and CRT fenv observe MXCSR.
        result = x86(_mm_getcsr(), 0x3fu, 0);
#elif defined(_MSC_VER) && defined(_M_IX86) && defined(_M_IX86_FP) && _M_IX86_FP >= 2
        unsigned short control, status;
        __asm {
            fnstcw control
            fnstsw status
        }
        result = x86(_mm_getcsr(), control, status);
#elif defined(__SSE2__) && (defined(__x86_64__) || defined(__i386__)) && !defined(_MSC_VER)
        const auto csr = _mm_getcsr();
        unsigned short control, status;
        __asm__ volatile("fnstcw %0" : "=m"(control));
        __asm__ volatile("fnstsw %0" : "=a"(status));
        result = x86(csr, control, status);
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__)) && !defined(_MSC_VER)
        std::uint64_t fpcr,fpsr;
        __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr) :: "memory");
        __asm__ volatile("mrs %0, fpsr" : "=r"(fpsr) :: "memory");
        result=arm64(fpcr,fpsr);
#endif
        // Other FP implementations render normally until their controls and
        // sticky status are explicitly covered.
        return result;
    }
};
// Signatures are local to one immutable model. Hidden frames take the trivial
// clear path and are never cached. Keep float representations, including -0.
struct FrameSignature {
    unsigned width = 0, height = 0;
    bool smoothing = false;
    std::array<float,10> scalars{};
    FrameFloatEnvironment environment;
    std::map<std::string,float,std::less<>> variables;
    bool prepare(const psb::Pose& pose, unsigned w, unsigned h) {
        if (pose.variables.size() > 256) return false;
        std::size_t remaining = 65536;
        for (const auto& item : pose.variables) {
            if (item.first.size() > remaining) return false;
            remaining -= item.first.size();
        }
        environment = FrameFloatEnvironment::observe();
        if (!environment.masked) return false;
        width = w; height = h;
        smoothing = pose.smoothing;
        scalars = {pose.x,pose.y,pose.scale,pose.mesh_ratio,pose.rot,pose.grayscale,
                   pose.color[0],pose.color[1],pose.color[2],pose.color[3]};
        return true;
    }
    void rendered() noexcept { environment.flags = FrameFloatEnvironment::observe().flags; }
    bool matches(const FrameSignature& other, const psb::Pose& pose) const {
        if (width != other.width || height != other.height
                || smoothing != other.smoothing
                || environment.arm_control != other.environment.arm_control
                || environment.x87_control != other.environment.x87_control
                || environment.sse_control != other.environment.sse_control
                || (other.environment.flags & environment.flags) != environment.flags
                || std::memcmp(scalars.data(),other.scalars.data(),sizeof(float)*scalars.size()) != 0
                || variables.size() != pose.variables.size()) return false;
        auto saved = variables.begin();
        for (const auto& item : pose.variables) {
            if (item.first != saved->first || std::memcmp(&item.second,&saved->second,sizeof(float)) != 0)
                return false;
            ++saved;
        }
        return true;
    }
    void swap(FrameSignature& other) noexcept {
        std::swap(width,other.width); std::swap(height,other.height);
        std::swap(smoothing,other.smoothing);
        scalars.swap(other.scalars); std::swap(environment,other.environment); variables.swap(other.variables);
    }
};
} // namespace serica::psb
