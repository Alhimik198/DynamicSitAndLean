#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace DynamicSitAndLean
{
    // Height of a water plane at (x, y). A river is placed at an angle, so one
    // surface height would be wrong along its length: the engine keeps the plane
    // equation (normal . p = constant) for exactly this.
    // Returns false when the plane is near-vertical and cannot be solved for z.
    bool WaterHeightFromPlane(float nx, float ny, float nz, float constant,
                              float x, float y, float& outZ) noexcept;

    // Axis-aligned footprint test. hx/hy are half-extents.
    bool PointInAabbXY(float cx, float cy, float hx, float hy,
                       float x, float y, float margin) noexcept;

    // Decides a single water volume against a spot. Separated out so the whole
    // rule is unit-testable: a live test found the first version drowned dry land
    // because the plane was extrapolated far beyond the water it belongs to.
    //
    //   boxMinZ/boxMaxZ  the volume's vertical extent
    //   planeZ           water height at this (x, y), from the plane
    //   hasPlane         false when the plane could not be solved
    //   floorZ           the marker's floor
    //
    // Rejects only when the water really stands above the floor, and only where
    // the surface itself is: a plane height outside the volume's own slab means
    // the point is past the end of this water, not under it. Water more than 300
    // units above the floor is treated as another storey, not a wet seat.
    bool WaterRejectsSpot(float planeZ, bool hasPlane, float boxMinZ, float boxMaxZ,
                          float floorZ, float minDepth, float planeNz, float& outWaterZ) noexcept;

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

        struct Surface
        {
            int         index{ 0 };
            std::string name;   // the shape's name, usually the nif
            float       minX{ 0.0f }, minY{ 0.0f }, minZ{ 0.0f };
            float       maxX{ 0.0f }, maxY{ 0.0f }, maxZ{ 0.0f };
            float       nx{ 0.0f }, ny{ 0.0f }, nz{ 1.0f }, constant{ 0.0f };
            bool        hasPlane{ false };
        };

        // What a rejection was based on, for the diagnostics export.
        struct Hit
        {
            bool        rejected{ false };
            int         index{ -1 };
            std::string name;
            float       waterZ{ 0.0f };
            float       floorZ{ 0.0f };
            float       boxMinZ{ 0.0f };
            float       boxMaxZ{ 0.0f };
        };

        void Tick(float dtSec);
        void Invalidate();

        // True when water stands above floorZ at (x, y) by more than minDepth.
        [[nodiscard]] bool IsUnderWater(float x, float y, float floorZ,
                                       float minDepth = 24.0f, Hit* outHit = nullptr) const;

        [[nodiscard]] std::vector<Surface> GetSurfaces() const;
        [[nodiscard]] std::size_t          SurfaceCount() const;
        // Water surfaces the engine loaded that carry no bound box, and are
        // therefore skipped: an empty village is worse than a marker in a puddle.
        [[nodiscard]] int                  SkippedNoBoundsCount() const;

    private:
        WaterQuery() = default;

        void Refresh();

        mutable std::mutex   mutex_;
        std::vector<Surface> surfaces_;
        int                  skippedNoBounds_{ 0 };
        float                timer_{ 0.0f };
    };
}
