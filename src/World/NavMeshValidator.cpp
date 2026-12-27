#ifndef DSL_UNIT_TEST
#include "PCH.h"
#include <RE/B/BSNavmesh.h>
#include <RE/G/GridCellArray.h>
#include <RE/N/NavMesh.h>
#endif

#include "World/NavMeshValidator.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace DynamicSitAndLean
{
    namespace
    {
        inline std::int32_t BucketCoord(float v) noexcept
        {
            return static_cast<std::int32_t>(std::floor(v / NavMeshSpatialGrid::kBucketSize));
        }

        constexpr std::uint64_t PackBucketKey(std::int32_t bx, std::int32_t by) noexcept
        {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(bx)) << 32) |
                   static_cast<std::uint64_t>(static_cast<std::uint32_t>(by));
        }
    }

    void NavMeshSpatialGrid::Clear()
    {
        tris_.clear();
        buckets_.clear();
    }

    void NavMeshSpatialGrid::Reserve(std::size_t triCount)
    {
        tris_.reserve(triCount);
    }

    void NavMeshSpatialGrid::AddTriangle(const Math::Vec3& a, const Math::Vec3& b, const Math::Vec3& c,
                                         std::uint16_t flags)
    {
        if (!Math::IsFinite(a) || !Math::IsFinite(b) || !Math::IsFinite(c)) {
            return;
        }
        if (tris_.size() >= std::numeric_limits<std::uint32_t>::max()) {
            return;
        }

        NavTriRecord rec{};
        rec.a = a;
        rec.b = b;
        rec.c = c;
        rec.minX = std::min({ a.x, b.x, c.x });
        rec.maxX = std::max({ a.x, b.x, c.x });
        rec.minY = std::min({ a.y, b.y, c.y });
        rec.maxY = std::max({ a.y, b.y, c.y });
        rec.minZ = std::min({ a.z, b.z, c.z });
        rec.maxZ = std::max({ a.z, b.z, c.z });
        rec.flags = flags;

        const std::int32_t bx0 = BucketCoord(rec.minX);
        const std::int32_t bx1 = BucketCoord(rec.maxX);
        const std::int32_t by0 = BucketCoord(rec.minY);
        const std::int32_t by1 = BucketCoord(rec.maxY);
        if ((bx1 - bx0) > 32 || (by1 - by0) > 32) {
            return;
        }

        const std::uint32_t idx = static_cast<std::uint32_t>(tris_.size());
        tris_.push_back(rec);

        for (std::int32_t by = by0; by <= by1; ++by) {
            for (std::int32_t bx = bx0; bx <= bx1; ++bx) {
                buckets_[PackBucketKey(bx, by)].push_back(idx);
            }
        }
    }

    bool NavMeshSpatialGrid::QueryNearest(
        const Math::Vec3& pt,
        float floorZ,
        float maxHorizDist,
        float maxVertDist,
        Math::Vec3& outClosest,
        float& outHorizDist,
        std::uint16_t* outFlags) const noexcept
    {
        if (tris_.empty() || maxHorizDist < 0.0f || maxVertDist < 0.0f) {
            return false;
        }

        const std::int32_t bx0 = BucketCoord(pt.x - maxHorizDist);
        const std::int32_t bx1 = BucketCoord(pt.x + maxHorizDist);
        const std::int32_t by0 = BucketCoord(pt.y - maxHorizDist);
        const std::int32_t by1 = BucketCoord(pt.y + maxHorizDist);

        bool       found = false;
        float      bestDistSq = maxHorizDist * maxHorizDist;
        float      bestDist = maxHorizDist;
        Math::Vec3 bestPt{};
        std::uint16_t bestFlags = 0;

        for (std::int32_t by = by0; by <= by1; ++by) {
            for (std::int32_t bx = bx0; bx <= bx1; ++bx) {
                const auto it = buckets_.find(PackBucketKey(bx, by));
                if (it == buckets_.end()) {
                    continue;
                }
                for (const std::uint32_t idx : it->second) {
                    const auto& t = tris_[idx];
                    if (t.maxZ < floorZ - maxVertDist || t.minZ > floorZ + maxVertDist) {
                        continue;
                    }
                    if (t.maxX < pt.x - bestDist || t.minX > pt.x + bestDist) {
                        continue;
                    }
                    if (t.maxY < pt.y - bestDist || t.minY > pt.y + bestDist) {
                        continue;
                    }

                    const Math::Vec3 q = Math::ClosestPointOnTriangle2D(pt.x, pt.y, t.a, t.b, t.c);
                    if (std::fabs(q.z - floorZ) > maxVertDist) {
                        continue;
                    }

                    const float dx = q.x - pt.x;
                    const float dy = q.y - pt.y;
                    const float d2 = dx * dx + dy * dy;
                    if (!found ? (d2 <= bestDistSq) : (d2 < bestDistSq)) {
                        found = true;
                        bestDistSq = d2;
                        bestDist = std::sqrt(d2);
                        bestPt = q;
                        bestFlags = t.flags;
                        if (bestDistSq <= 1.0f) {
                            outClosest = bestPt;
                            outHorizDist = bestDist;
                            if (outFlags) {
                                *outFlags = bestFlags;
                            }
                            return true;
                        }
                    }
                }
            }
        }

        if (!found) {
            return false;
        }
        outClosest = bestPt;
        outHorizDist = bestDist;
        if (outFlags) {
            *outFlags = bestFlags;
        }
        return true;
    }

#ifndef DSL_UNIT_TEST
    AttachedCellList GatherOverlappingAttachedCells(
        RE::TESObjectCELL* hintCell,
        const RE::NiPoint3& pos,
        float radius)
    {
        AttachedCellList out{};
        if (hintCell && hintCell->IsInteriorCell()) {
            if (hintCell->IsAttached()) {
                out.TryAdd(hintCell);
            }
            return out;
        }

        const float safeRadius = std::max(radius, 0.0f);
        if (auto* tes = RE::TES::GetSingleton();
            tes && tes->gridCells && tes->gridCells->cells &&
            tes->gridCells->length > 0 && tes->gridCells->length <= 25) {
            const auto len = tes->gridCells->length;
            for (std::uint32_t x = 0; x < len; ++x) {
                for (std::uint32_t y = 0; y < len; ++y) {
                    auto* c = tes->gridCells->GetCell(x, y);
                    if (!c || !c->IsAttached() || c->IsInteriorCell()) {
                        continue;
                    }
                    if (const auto* ext = c->GetCoordinates()) {
                        if (!Math::DoesRangeOverlapExteriorCell(pos.x, pos.y, safeRadius, ext->cellX, ext->cellY)) {
                            continue;
                        }
                    }
                    out.TryAdd(c);
                }
            }
        }

        if (out.empty() && hintCell && hintCell->IsAttached()) {
            out.TryAdd(hintCell);
        }
        return out;
    }

    NavMeshValidator& NavMeshValidator::Get()
    {
        static NavMeshValidator instance;
        return instance;
    }

    const NavMeshSpatialGrid* NavMeshValidator::EnsureCellGrid(RE::TESObjectCELL* cell)
    {
        if (!cell || !cell->IsAttached()) {
            return nullptr;
        }
        const RE::FormID cid = cell->GetFormID();
        if (const auto it = cellGrids_.find(cid); it != cellGrids_.end()) {
            return &it->second;
        }

        const auto* nmArr = cell->GetRuntimeData().navMeshes;
        if (!nmArr) {
            // Do not cache an empty grid before the cell's navmesh array is attached.
            return nullptr;
        }

        NavMeshSpatialGrid grid;
        {
            std::size_t totalTris = 0;
            for (const auto& ptr : nmArr->navMeshes) {
                if (const auto* nm = ptr.get()) {
                    totalTris += nm->triangles.size();
                }
            }
            grid.Reserve(totalTris);

            using TF = RE::BSNavmeshTriangle::TriangleFlag;
            for (const auto& ptr : nmArr->navMeshes) {
                const auto* nm = ptr.get();
                if (!nm || nm->vertices.empty() || nm->triangles.empty()) {
                    continue;
                }
                const auto& verts = nm->vertices;
                const auto& tris = nm->triangles;
                for (const auto& t : tris) {
                    if (t.triangleFlags.any(TF::kDeleted)) {
                        continue;
                    }
                    if (t.vertices[0] >= verts.size() ||
                        t.vertices[1] >= verts.size() ||
                        t.vertices[2] >= verts.size()) {
                        continue;
                    }
                    grid.AddTriangle(
                        Math::ToVec3(verts[t.vertices[0]].location),
                        Math::ToVec3(verts[t.vertices[1]].location),
                        Math::ToVec3(verts[t.vertices[2]].location),
                        static_cast<std::uint16_t>(t.triangleFlags.underlying()));
                }
            }
        }

        auto [insIt, _] = cellGrids_.emplace(cid, std::move(grid));
        return &insIt->second;
    }

    NavMeshQueryResult NavMeshValidator::FindNearestPoint(
        RE::TESObjectCELL* hintCell,
        const RE::NiPoint3& pos,
        float floorZ,
        float maxHorizDist,
        float maxVertDist)
    {
        NavMeshQueryResult best{};
        const auto cells = GatherOverlappingAttachedCells(hintCell, pos, maxHorizDist);
        const Math::Vec3 qPos = Math::ToVec3(pos);
        float curMaxDist = maxHorizDist;

        for (auto* c : cells) {
            const auto* grid = EnsureCellGrid(c);
            if (!grid || grid->Empty()) {
                continue;
            }
            Math::Vec3 pt{};
            float dist = 0.0f;
            std::uint16_t triFlags = 0;
            if (grid->QueryNearest(qPos, floorZ, curMaxDist, maxVertDist, pt, dist, &triFlags)) {
                if (!best.found || dist < best.horizDist) {
                    best.found = true;
                    best.closestPt = Math::ToNi(pt);
                    best.horizDist = dist;
                    best.triangleFlags = triFlags;
                    best.vertDelta = std::fabs(pt.z - floorZ);
                    curMaxDist = dist;
                    if (dist <= 1.0f) {
                        break;
                    }
                }
            }
        }
        return best;
    }

    void NavMeshValidator::EnqueuePrewarm(RE::FormID cellID)
    {
        if (cellID == 0 || cellGrids_.contains(cellID)) {
            return;
        }
        if (std::find(prewarmQueue_.begin(), prewarmQueue_.end(), cellID) != prewarmQueue_.end()) {
            return;
        }
        prewarmQueue_.push_back(cellID);
    }

    void NavMeshValidator::TickPrewarm()
    {
        // One cell per frame: building an exterior cell's grid walks thousands of
        // triangles, and that cost is not covered by the scanner's ray budget.
        while (!prewarmQueue_.empty()) {
            const RE::FormID cid = prewarmQueue_.front();
            prewarmQueue_.pop_front();
            if (cellGrids_.contains(cid)) {
                continue;
            }
            auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(cid);
            if (!cell || !cell->IsAttached()) {
                continue;
            }
            if (EnsureCellGrid(cell) != nullptr) {
                return;  // built one, yield the rest of the frame
            }
            // navMeshes not attached yet: retry on a later frame.
            prewarmQueue_.push_back(cid);
            return;
        }
    }

    void NavMeshValidator::InvalidateCell(RE::FormID cellID)
    {
        cellGrids_.erase(cellID);
        std::erase(prewarmQueue_, cellID);
    }

    void NavMeshValidator::Clear()
    {
        cellGrids_.clear();
        prewarmQueue_.clear();
    }
#endif
}
