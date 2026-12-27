#pragma once

#include <mutex>
#include <vector>

namespace DynamicSitAndLean
{
    // Height of a water plane at (x, y). A river mesh is placed at an angle, so a
    // single surface height would be wrong along its length: the engine keeps the
    // plane equation (normal . p = constant) for exactly this.
    // Returns false when the plane is near-vertical and cannot be solved for z.
    bool WaterHeightFromPlane(float nx, float ny, float nz, float constant,
                              float x, float y, float& outZ) noexcept;

    // Axis-aligned footprint test. hx/hy are half-extents.
    bool PointInAabbXY(float cx, float cy, float hx, float hy,
                       float x, float y, float margin) noexcept;

    // Every water surface the engine currently has loaded, from TESWaterSystem.
    //
    // This replaces guessing from a reference's own bound: the Whiterun brook is
    // one activator whose model also contains the road, so its bound covers the
    // whole street, while the water object covers only the water and carries the
    // slope with it.
    class WaterQuery
    {
    public:
        static WaterQuery& Get();

        // Rebuilt on a timer from the render thread's data; cheap to call often.
        void Tick(float dtSec);
        void Invalidate();

        // True when water stands above floorZ at (x, y) by more than tolerance.
        [[nodiscard]] bool IsUnderWater(float x, float y, float floorZ,
                                       float tolerance = 6.0f) const;

        [[nodiscard]] std::size_t VolumeCount() const;

    private:
        WaterQuery() = default;

        struct Volume
        {
            float cx{ 0.0f }, cy{ 0.0f }, cz{ 0.0f };
            float hx{ 0.0f }, hy{ 0.0f }, hz{ 0.0f };
            float nx{ 0.0f }, ny{ 0.0f }, nz{ 1.0f }, constant{ 0.0f };
            bool  hasPlane{ false };
        };

        void Refresh();

        mutable std::mutex  mutex_;
        std::vector<Volume> volumes_;
        float               timer_{ 0.0f };
    };
}
