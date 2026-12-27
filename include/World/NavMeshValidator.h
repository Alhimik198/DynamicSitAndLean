#pragma once

#include "Core/MathUtils.h"

#include <array>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

namespace DynamicSitAndLean
{
    struct NavTriRecord
    {
        Math::Vec3 a{};
        Math::Vec3 b{};
        Math::Vec3 c{};
        float      minX{ 0.0f };
        float      maxX{ 0.0f };
        float      minY{ 0.0f };
        float      maxY{ 0.0f };
        float      minZ{ 0.0f };
        float      maxZ{ 0.0f };
        // The navmesh triangle's own flags, carried through so a caller can ask
        // what the engine says about the ground here. CommonLibSSE names only
        // seven of the sixteen bits, and none of them is water, so the raw value
        // is reported rather than interpreted.
        std::uint16_t flags{ 0 };
    };

    class NavMeshSpatialGrid
    {
    public:
        static constexpr float kBucketSize = 256.0f;

        void Clear();
        void Reserve(std::size_t triCount);
        void AddTriangle(const Math::Vec3& a, const Math::Vec3& b, const Math::Vec3& c,
                         std::uint16_t flags = 0);

        bool        Empty() const noexcept { return tris_.empty(); }
        std::size_t TriangleCount() const noexcept { return tris_.size(); }

        bool QueryNearest(
            const Math::Vec3& pt,
            float floorZ,
            float maxHorizDist,
            float maxVertDist,
            Math::Vec3& outClosest,
            float& outHorizDist,
            std::uint16_t* outFlags = nullptr) const noexcept;

    private:
        std::vector<NavTriRecord>                                tris_;
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> buckets_;
    };

#ifndef DSL_UNIT_TEST
    struct NavMeshQueryResult
    {
        bool         found{ false };
        RE::NiPoint3 closestPt{};
        float        horizDist{ 0.0f };
        float        vertDelta{ 0.0f };
        // Flags of the triangle the point landed on; 0 when nothing was found.
        std::uint16_t triangleFlags{ 0 };
    };

    // Result of a cell gather. Fixed capacity (the exterior grid is at most 5x5 = 25
    // cells plus the hint cell), so the query needs no heap allocation even though it
    // runs once per candidate spot.
    struct AttachedCellList
    {
        static constexpr std::size_t kCapacity = 32;

        std::array<RE::TESObjectCELL*, kCapacity> cells{};
        std::size_t                               count{ 0 };

        [[nodiscard]] auto begin() const noexcept { return cells.data(); }
        [[nodiscard]] auto end() const noexcept { return cells.data() + count; }
        [[nodiscard]] bool empty() const noexcept { return count == 0; }

        bool TryAdd(RE::TESObjectCELL* c) noexcept
        {
            if (!c || count >= kCapacity) {
                return false;
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (cells[i] == c) {
                    return false;
                }
            }
            cells[count++] = c;
            return true;
        }
    };

    // Shared helper used by both NavMeshValidator and MarkerManager to gather
    // all attached cells whose 4096-unit exterior bounds overlap [pos +- radius].
    AttachedCellList GatherOverlappingAttachedCells(
        RE::TESObjectCELL* hintCell,
        const RE::NiPoint3& pos,
        float radius);

    class NavMeshValidator
    {
    public:
        static NavMeshValidator& Get();

        NavMeshQueryResult FindNearestPoint(
            RE::TESObjectCELL* hintCell,
            const RE::NiPoint3& pos,
            float floorZ,
            float maxHorizDist,
            float maxVertDist);

        void InvalidateCell(RE::FormID cellID);
        void Clear();

        // Build grids off the first-validation frame: a cell is queued when it finishes
        // loading and TickPrewarm() builds at most one grid per frame. On-demand building
        // in EnsureCellGrid() stays as the correctness fallback.
        void EnqueuePrewarm(RE::FormID cellID);
        void TickPrewarm();

    private:
        NavMeshValidator() = default;

        const NavMeshSpatialGrid* EnsureCellGrid(RE::TESObjectCELL* cell);

        std::unordered_map<RE::FormID, NavMeshSpatialGrid> cellGrids_;
        std::deque<RE::FormID>                             prewarmQueue_;
    };
#endif
}
