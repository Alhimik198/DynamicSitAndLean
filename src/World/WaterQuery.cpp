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

    WaterQuery& WaterQuery::Get()
    {
        static WaterQuery instance;
        return instance;
    }

    std::size_t WaterQuery::VolumeCount() const
    {
        std::scoped_lock lk(mutex_);
        return volumes_.size();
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

        std::vector<Volume> built;
        {
            RE::BSSpinLockGuard guard(sys->lock);
            built.reserve(sys->waterObjects.size());
            for (const auto& wo : sys->waterObjects) {
                if (!wo) {
                    continue;
                }
                Volume base{};
                base.nx = wo->plane.normal.x;
                base.ny = wo->plane.normal.y;
                base.nz = wo->plane.normal.z;
                base.constant = wo->plane.constant;
                base.hasPlane = std::fabs(base.nz) >= 0.1f;

                bool anyBound = false;
                for (const auto& mb : wo->multiBounds) {
                    if (!mb) {
                        continue;
                    }
                    Volume v = base;
                    v.cx = mb->center.x;
                    v.cy = mb->center.y;
                    v.cz = mb->center.z;
                    // size is the half-extent of the box.
                    v.hx = std::fabs(mb->size.x);
                    v.hy = std::fabs(mb->size.y);
                    v.hz = std::fabs(mb->size.z);
                    built.push_back(v);
                    anyBound = true;
                }
                if (anyBound) {
                    continue;
                }
                // No multibound: fall back to the shape's own world bound. That is a
                // sphere, so it over-covers the corners, but the height still comes
                // from the plane and a spot above the water is let through anyway.
                if (auto* shape = wo->shape.get()) {
                    const auto& wb = shape->worldBound;
                    if (wb.radius <= 0.0f) {
                        continue;
                    }
                    Volume v = base;
                    v.cx = wb.center.x;
                    v.cy = wb.center.y;
                    v.cz = wb.center.z;
                    v.hx = wb.radius;
                    v.hy = wb.radius;
                    v.hz = wb.radius;
                    built.push_back(v);
                }
            }
        }

        std::scoped_lock lk(mutex_);
        volumes_.swap(built);
    }
#endif

    bool WaterQuery::IsUnderWater(float x, float y, float floorZ, float tolerance) const
    {
        std::scoped_lock lk(mutex_);
        for (const auto& v : volumes_) {
            if (!PointInAabbXY(v.cx, v.cy, v.hx, v.hy, x, y, 0.0f)) {
                continue;
            }
            float waterZ = v.cz + v.hz;
            if (v.hasPlane) {
                float planeZ = 0.0f;
                if (WaterHeightFromPlane(v.nx, v.ny, v.nz, v.constant, x, y, planeZ)) {
                    // Only trust the plane where it agrees with the box it came
                    // with: a stale or mis-signed constant must not flood a cell.
                    if (planeZ >= v.cz - v.hz - 32.0f && planeZ <= v.cz + v.hz + 32.0f) {
                        waterZ = planeZ;
                    }
                }
            }
            if (waterZ > floorZ + tolerance) {
                return true;
            }
        }
        return false;
    }
}
