// SPDX-License-Identifier: GPL-3.0-or-later
// Private to the compositor. A new parent control surface uses fresh values
// for every multiplication. Only the factors determined by the child's
// position in the parent's rest rectangle can survive a pose change.
struct GridCacheState {
    static constexpr std::size_t lanes=4;
    struct Block { std::array<std::array<double,lanes>,16> weights; };
    struct Entry {
        std::array<double,52> key{};
        FrameFloatEnvironment environment;
        std::vector<Block> blocks;
        bool observed=false,complete=false;
    };
    static constexpr std::size_t max_blocks=(4u<<20)/sizeof(Block);
    std::array<Entry,128> entries;
    std::size_t retained_blocks=0;

    Entry* select(std::size_t index,const Draw& d) {
        if (index>=entries.size() || !d.parent || !d.parent->active || d.parent->parent ||
            d.rigid_tail || d.grid.point_count()<16) return nullptr;
        const auto now=FrameFloatEnvironment::observe();
        if (!now.masked) return nullptr;
        std::array<double,52> key{};
        std::size_t i=0;
        const auto affine=[&](const Transform& m) {
            for (double v : {m.a,m.b,m.c,m.d,m.x,m.y}) key[i++]=v;
        };
        affine(d.transform);
        affine(d.parent->rest);
        const auto& p=d.parent->bounds;
        for (double v : {p.width,p.height,p.origin_x,p.origin_y,double(d.icon->width),double(d.icon->height),
                         d.origin.x,d.origin.y}) key[i++]=v;
        if (d.bent) for (auto point : d.patch) { key[i++]=point.x;key[i++]=point.y; }
        auto& slot=entries[index];
        // Division and the use of a child patch are encoded independently:
        // an all-zero patch is a valid and distinct deformation.
        const unsigned spec=2*(d.grid.y*(max_mesh_divisions+1)+d.grid.x)+unsigned(d.bent);
        auto& entry_spec=specifications[index];
        if (!slot.observed || entry_spec!=spec || std::memcmp(slot.key.data(),key.data(),sizeof(key)) ||
            slot.environment.arm_control!=now.arm_control || slot.environment.sse_control!=now.sse_control ||
            slot.environment.x87_control!=now.x87_control) {
            retained_blocks-=slot.blocks.capacity();
            std::vector<Block>().swap(slot.blocks);
            slot.key=key;slot.environment=now;entry_spec=spec;slot.observed=true;slot.complete=false;
            return nullptr;
        }
        if (slot.complete)
            return (now.flags&slot.environment.flags)==slot.environment.flags ? &slot : nullptr;
        if (slot.blocks.empty()) {
            const auto points=d.grid.point_count();
            const auto count=(points+lanes-1)/lanes;
            if (count>max_blocks-retained_blocks) return nullptr;
            try {
                std::vector<Block> prepared(count);
                if (prepared.capacity()>max_blocks-retained_blocks) return nullptr;
                slot.blocks.swap(prepared);
                retained_blocks+=slot.blocks.capacity();
            } catch (const std::bad_alloc&) { return nullptr; }
        }
        return &slot;
    }
    std::array<unsigned,128> specifications{};
};
GpuGridCache::GpuGridCache() noexcept=default;
GpuGridCache::~GpuGridCache()=default;
GpuGridCache::GpuGridCache(const GpuGridCache&) noexcept {}
GpuGridCache& GpuGridCache::operator=(const GpuGridCache&) noexcept { state_.reset();return *this; }

namespace {
template<class Append,class Triangle>
void visit_gpu_grid(const Draw& d,const Transform& viewport,GridCacheState::Entry* slot,
                    Append&& append,Triangle&& triangle) {
    if (!slot) {
        visit_grid_rows(d.grid,[&](double u,double v) {
            return append(vertex(d,viewport,u,v));
        },triangle);
        return;
    }
    const auto& patch=d.parent->placed;
    const auto finish=[&](Point p,double u,double v) { return append(Vertex{viewport.point(p.x,p.y),u,v}); };
    std::size_t index=0;
    if (slot->complete) {
        constexpr auto lanes=GridCacheState::lanes;
        const auto count=d.grid.point_count();
        std::array<double,lanes> xs,ys;
        visit_grid_rows(d.grid,[&](double u,double v) {
            const auto lane=index%lanes;
            if (!lane) {
                xs.fill(0);ys.fill(0);
                const auto& block=slot->blocks[index/lanes];
                const auto used=std::min(lanes,count-index);
                for (std::size_t k=0;k<patch.size();++k) {
                    for (std::size_t j=0;j<used;++j) {
                        xs[j]+=block.weights[k][j]*patch[k].x;
                        ys[j]+=block.weights[k][j]*patch[k].y;
                    }
                }
            }
            ++index;
            return finish({xs[lane],ys[lane]},u,v);
        },triangle);
        return;
    }
    visit_grid_rows(d.grid,[&](double u,double v) {
        const auto uv=d.parent->coordinates(unwarped_point(d,u,v));
        const auto horizontal=weights(uv.x),vertical=weights(uv.y);
        auto& block=slot->blocks[index/GridCacheState::lanes];
        const auto lane=index++%GridCacheState::lanes;
        Point point;
        for (std::size_t k=0;k<patch.size();++k) {
            const auto weight=vertical[k/4]*horizontal[k%4];
            block.weights[k][lane]=weight;
            point.x+=weight*patch[k].x;
            point.y+=weight*patch[k].y;
        }
        return finish(point,u,v);
    },triangle);
    slot->environment=FrameFloatEnvironment::observe();
    slot->complete=true;
}
} // namespace
