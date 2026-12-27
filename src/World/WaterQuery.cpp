#include "World/WaterQuery.h"

#include <algorithm>
#include <cmath>

#ifndef DSL_UNIT_TEST
#    include "RE/Skyrim.h"
#endif

namespace DynamicSitAndLean
{
    bool WaterHeightFromPlane(float nx, float ny, float nz, float constant,
                              float x, float y, float& outZ) noexcept
    {
        if (std::fabs(nz) < 0.1f) {
            return false;  // a wall of water, not a surface
        }
        outZ = (constant - nx * x - ny * y) / nz;
        return std::isfinite(outZ);
    }

    bool PointInAabbXY(float cx, float cy, float hx, float hy,
                       float x, float y, float margin) noexcept
    {
        return std::fabs(x - cx) <= hx + margin && std::fabs(y - cy) <= hy + margin;
    }

    bool WaterRejectsSpot(float planeZ, bool hasPlane, float boxMinZ, float boxMaxZ,
                          float floorZ, float minDepth, float planeNz, float& outWaterZ) noexcept
    {
        // A horizontal plane inside a tall volume is not a surface height: the
        // Whiterun brook reports plane [0,0,1,-3520] with a box 423 units tall,
        // which is just the reference's own z while the water itself slopes down
        // the hill. Believing it put the surface 250 units above dry seats.
        if (std::fabs(planeNz) > 0.99f && (boxMaxZ - boxMinZ) > 60.0f) {
            return false;
        }
        if (!hasPlane) {
            // No usable surface height. Do not guess: the box alone would forbid
            // everything under a tall water volume, dry ground included.
            return false;
        }
        // The plane is only the water's surface inside the volume it came with.
        // Outside that slab it is an extrapolation, and in a live test that
        // extrapolation rose above the riverbank and wiped out a whole village.
        if (planeZ < boxMinZ - 8.0f || planeZ > boxMaxZ + 8.0f) {
            return false;
        }
        outWaterZ = planeZ;
        const float depth = planeZ - floorZ;
        // Very deep "water" over a floor is another storey, not a wet seat: a
        // cellar under a canal, or the street below an aqueduct. Measured from the
        // surface rather than from the box, because the box is often a thin slab
        // around the surface while a streambed sits below it.
        if (depth > 300.0f) {
            return false;
        }
        return depth > minDepth;
    }

    WaterQuery& WaterQuery::Get()
    {
        static WaterQuery instance;
        return instance;
    }

    std::size_t WaterQuery::SurfaceCount() const
    {
        std::scoped_lock lk(mutex_);
        return surfaces_.size();
    }

    int WaterQuery::SkippedNoBoundsCount() const
    {
        std::scoped_lock lk(mutex_);
        return skippedNoBounds_;
    }

    std::vector<WaterQuery::Surface> WaterQuery::GetSurfaces() const
    {
        std::scoped_lock lk(mutex_);
        return surfaces_;
    }

    void WaterQuery::Invalidate()
    {
        timer_ = 0.0f;
        Refresh();
    }

    void WaterQuery::Tick(float dtSec)
    {
        timer_ -= dtSec;
        if (timer_ > 0.0f) {
            return;
        }
        // Water appears and disappears with cell loading, not every frame.
        timer_ = 2.0f;
        Refresh();
    }

#ifdef DSL_UNIT_TEST
    void WaterQuery::Refresh() {}
#else
    void WaterQuery::Refresh()
    {
        auto* sys = RE::TESWaterSystem::GetSingleton();
        if (!sys) {
            return;
        }

        std::vector<Surface> built;
        int                  skipped = 0;
        {
            RE::BSSpinLockGuard guard(sys->lock);
            built.reserve(sys->waterObjects.size());
            for (const auto& wo : sys->waterObjects) {
                if (!wo) {
                    continue;
                }
                std::string name;
                if (auto* shape = wo->shape.get()) {
                    if (const char* n = shape->name.c_str(); n && *n) {
                        name = n;
                    }
                }

                if (wo->multiBounds.empty()) {
                    // Only a bound box tells us where this water actually is. The
                    // shape's world bound is a sphere, and for a long river that
                    // sphere spans the whole settlement: using it as a footprint is
                    // what emptied Riverwood of markers. Skip instead of guess.
                    ++skipped;
                    continue;
                }

                for (const auto& mb : wo->multiBounds) {
                    if (!mb) {
                        continue;
                    }
                    Surface s{};
                    s.index = static_cast<int>(built.size());
                    s.name = name;
                    const float hx = std::fabs(mb->size.x);
                    const float hy = std::fabs(mb->size.y);
                    const float hz = std::fabs(mb->size.z);
                    s.minX = mb->center.x - hx;
                    s.maxX = mb->center.x + hx;
                    s.minY = mb->center.y - hy;
                    s.maxY = mb->center.y + hy;
                    s.minZ = mb->center.z - hz;
                    s.maxZ = mb->center.z + hz;
                    s.nx = wo->plane.normal.x;
                    s.ny = wo->plane.normal.y;
                    s.nz = wo->plane.normal.z;
                    s.constant = wo->plane.constant;
                    s.hasPlane = std::fabs(s.nz) >= 0.1f;
                    built.push_back(s);
                }
            }
        }

        std::scoped_lock lk(mutex_);
        surfaces_.swap(built);
        skippedNoBounds_ = skipped;
    }
#endif

    bool WaterQuery::IsUnderWater(float x, float y, float floorZ, float minDepth, Hit* outHit) const
    {
        std::scoped_lock lk(mutex_);
        for (const auto& s : surfaces_) {
            const float cx = (s.minX + s.maxX) * 0.5f;
            const float cy = (s.minY + s.maxY) * 0.5f;
            const float hx = (s.maxX - s.minX) * 0.5f;
            const float hy = (s.maxY - s.minY) * 0.5f;
            if (!PointInAabbXY(cx, cy, hx, hy, x, y, 0.0f)) {
                continue;
            }
            float planeZ = 0.0f;
            const bool solved = s.hasPlane &&
                                WaterHeightFromPlane(s.nx, s.ny, s.nz, s.constant, x, y, planeZ);
            float waterZ = 0.0f;
            if (WaterRejectsSpot(planeZ, solved, s.minZ, s.maxZ, floorZ, minDepth, s.nz, waterZ)) {
                if (outHit) {
                    outHit->rejected = true;
                    outHit->index = s.index;
                    outHit->name = s.name;
                    outHit->waterZ = waterZ;
                    outHit->floorZ = floorZ;
                    outHit->boxMinZ = s.minZ;
                    outHit->boxMaxZ = s.maxZ;
                }
                return true;
            }
        }
        return false;
    }
}
