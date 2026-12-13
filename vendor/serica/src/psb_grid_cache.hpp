// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "serica/psb_gpu_frame.hpp"
#include <memory>

namespace serica::psb {
struct GridCacheState;
// The cache owns only optional interpolation coefficients. Cloning a player
// starts with a cold cache; model state and rendered images remain independent.
class GpuGridCache {
public:
    GpuGridCache() noexcept;
    ~GpuGridCache();
    GpuGridCache(const GpuGridCache&) noexcept;
    GpuGridCache& operator=(const GpuGridCache&) noexcept;
private:
    std::unique_ptr<GridCacheState> state_;
    friend GpuFramePlan prepare_cached_gpu_frame(std::shared_ptr<const PsbModel>,const Pose&,
                                                 unsigned,unsigned,GpuGridCache&);
};
GpuFramePlan prepare_cached_gpu_frame(std::shared_ptr<const PsbModel>,const Pose&,
                                      unsigned width,unsigned height,GpuGridCache&);
} // namespace serica::psb
