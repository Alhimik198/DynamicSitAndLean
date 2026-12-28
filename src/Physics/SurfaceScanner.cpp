#include "PCH.h"
#include "Core/TextUtils.h"
#include "Physics/SurfaceScanner.h"

#include "Core/MathUtils.h"
#include "World/MarkerManager.h"
#include "World/NavMeshValidator.h"
#include "World/PresetStore.h"

#include <RE/T/TESHavokUtilities.h>

namespace DynamicSitAndLean
{
    namespace
    {
        constexpr float kTileSize = 128.0f;

        // Worst-case logical ray count of each validation chain, used to reserve frame
        // budget before a chain starts. Keep in sync with TryValidate* if they change.
        //   sit : top, approach floor, navmesh LOS, 3 companion, 3 headroom, knee, chest
        //   rail: rail top, stand floor, navmesh LOS, 2 over-rail, 2 lateral, headroom, passage
        //   wall: stand floor, navmesh LOS, 4 continuity, 2 side floor, headroom, passage
        constexpr int kSitChainRays = 11;
        constexpr int kRailChainRays = 9;
        constexpr int kWallChainRays = 10;

        constexpr int   kMaxQueueSize = 4096;
        constexpr int   kMaxRejectedEntries = 160;
        constexpr std::uint64_t kRejectedTtlMs = 8000;

        std::uint64_t NowMs() noexcept
        {
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        }

        bool IsSolidLayer(RE::COL_LAYER layer, bool allowTrees) noexcept
        {
            switch (layer) {
            case RE::COL_LAYER::kStatic:
            case RE::COL_LAYER::kAnimStatic:
            case RE::COL_LAYER::kTerrain:
            case RE::COL_LAYER::kGround:
            case RE::COL_LAYER::kTransparent:
                return true;
            case RE::COL_LAYER::kTrees:
                return allowTrees;
            default:
                return false;
            }
        }

        // Records which object a validated spot sits on. Telemetry only: nothing
        // in the placement rules reads these fields.
        // Same three sources IsRefHazardOrFurniture consults: editor ID, display
        // name, model path. formType 34 (MovableStatic) often has no name at all,
        // which is why the model path has to be checked too.
        bool IsBulkyOrContainerRef(RE::TESObjectREFR* ref) noexcept
        {
            if (!ref) {
                return false;
            }
            auto* base = ref->GetBaseObject();
            if (!base) {
                return false;
            }
            if (IsRailUnsuitableFormType(static_cast<std::uint8_t>(base->GetFormType()))) {
                return true;
            }
            if (const char* edid = base->GetFormEditorID(); edid && *edid && IsBulkyObjectName(edid)) {
                return true;
            }
            if (const char* name = base->GetName(); name && *name && IsBulkyObjectName(name)) {
                return true;
            }
            if (const auto* model = skyrim_cast<RE::TESModel*>(base)) {
                if (const char* path = model->GetModel(); path && *path && IsBulkyObjectName(path)) {
                    return true;
                }
            }
            return false;
        }

        void FillHitInfo(CandidateSpot& spot, RE::TESObjectREFR* ref) noexcept
        {
            if (!ref) {
                return;
            }
            spot.hitRefID = ref->GetFormID();
            if (auto* base = ref->GetBaseObject()) {
                spot.hitBaseID = base->GetFormID();
                spot.hitFormType = static_cast<std::uint8_t>(base->GetFormType());
                const char* edid = base->GetFormEditorID();
                if (edid && *edid) {
                    spot.hitName = edid;
                }
            }
            if (spot.hitName.empty()) {
                const char* nm = ref->GetDisplayFullName();
                spot.hitName = (nm && *nm) ? GameTextToUtf8(nm) : std::string{};
            }
            if (auto* base = ref->GetBaseObject()) {
                if (const auto* model = skyrim_cast<RE::TESModel*>(base)) {
                    if (const char* path = model->GetModel(); path && *path) {
                        spot.hitModel = path;
                    }
                }
            }
        }

        const char* RejectReasonName(RejectReason r) noexcept
        {
            switch (r) {
            case RejectReason::kSideSlope: return "side_slope";
            case RejectReason::kHazard: return "hazard";
            case RejectReason::kCluttered: return "cluttered";
            case RejectReason::kNoTop: return "no_top";
            case RejectReason::kHeight: return "height";
            case RejectReason::kSlope: return "slope";
            case RejectReason::kUneven: return "uneven";
            case RejectReason::kHeadroom: return "headroom";
            case RejectReason::kNoApproach: return "no_approach";
            case RejectReason::kWater: return "water";
            case RejectReason::kBlocked: return "blocked";
            case RejectReason::kTilt: return "tilt";
            case RejectReason::kUnevenWall: return "uneven_wall";
            case RejectReason::kNoFloor: return "no_floor";
            case RejectReason::kLedgeDrop: return "ledge_drop";
            case RejectReason::kNarrow: return "narrow";
            case RejectReason::kSolidWall: return "solid_wall";
            case RejectReason::kNoRailTop: return "no_rail_top";
            case RejectReason::kShortRail: return "short_rail";
            case RejectReason::kSpacing: return "spacing";
            case RejectReason::kVanilla: return "vanilla";
            case RejectReason::kDoor: return "door";
            case RejectReason::kFire: return "fire";
            case RejectReason::kBulky: return "bulky_not_rail";
            case RejectReason::kNoNavMesh: return "no_navmesh";
            case RejectReason::kNavMeshBlocked: return "navmesh_blocked";
            case RejectReason::kFiltered:
            case RejectReason::kCount:
                break;
            }
            return "filtered";
        }

        RejectReason MapFilterReason(const char* r) noexcept
        {
            if (!r) return RejectReason::kFiltered;
            const std::string_view sv(r);
            if (sv == "spacing") return RejectReason::kSpacing;
            if (sv == "vanilla") return RejectReason::kVanilla;
            if (sv == "door") return RejectReason::kDoor;
            if (sv == "fire") return RejectReason::kFire;
            if (sv.starts_with("water")) return RejectReason::kWater;
            if (sv == "cluttered") return RejectReason::kCluttered;
            return RejectReason::kFiltered;
        }

        // Bit 9 of BSNavmeshTriangle::triangleFlags. Unnamed in CommonLibSSE;
        // established from a live test where flooded spots read 0x800|0x200 and
        // dry ones 0x800, 0x840 or 0x801.
        constexpr std::uint16_t kNavFlagWater = 0x200;

        // "name | model" for a reference, for the hazard tally.
        std::string DescribeRef(RE::TESObjectREFR* ref)
        {
            if (!ref) {
                return "<null>";
            }
            auto* base = ref->GetBaseObject();
            if (!base) {
                return "<no base>";
            }
            std::string out;
            if (const char* edid = base->GetFormEditorID(); edid && *edid) {
                out = edid;
            } else if (const char* nm = base->GetName(); nm && *nm) {
                out = nm;
            }
            if (const auto* model = skyrim_cast<RE::TESModel*>(base)) {
                if (const char* path = model->GetModel(); path && *path) {
                    if (!out.empty()) {
                        out += " | ";
                    }
                    out += path;
                }
            }
            // A localised name can be in the game's code page rather than UTF-8, and
            // this string is reported in the telemetry JSON.
            return out.empty() ? std::format("0x{:08X}", base->GetFormID()) : GameTextToUtf8(out);
        }

        bool IsPiercableLayer(RE::COL_LAYER layer) noexcept
        {
            switch (layer) {
            case RE::COL_LAYER::kBiped:
            case RE::COL_LAYER::kBipedNoCC:
            case RE::COL_LAYER::kCharController:
            case RE::COL_LAYER::kDeadBip:
            case RE::COL_LAYER::kWeapon:
            case RE::COL_LAYER::kProjectile:
            case RE::COL_LAYER::kTrigger:
            case RE::COL_LAYER::kClutter:
            case RE::COL_LAYER::kDebrisSmall:
            case RE::COL_LAYER::kDebrisLarge:
            case RE::COL_LAYER::kCloudTrap:
            case RE::COL_LAYER::kSpell:
            case RE::COL_LAYER::kConeProjectile:
            case RE::COL_LAYER::kNonCollidable:
            case RE::COL_LAYER::kPortal:
            case RE::COL_LAYER::kAcousticSpace:
            case RE::COL_LAYER::kActorZone:
            case RE::COL_LAYER::kProjectileZone:
            case RE::COL_LAYER::kCameraSphere:
            case RE::COL_LAYER::kDoorDetection:
            case RE::COL_LAYER::kWard:
                return true;
            default:
                return false;
            }
        }

        constexpr std::array<std::pair<float, float>, 8> kDirections{
            std::pair{  1.0f,  0.0f },
            std::pair{  0.70710678f,  0.70710678f },
            std::pair{  0.0f,  1.0f },
            std::pair{ -0.70710678f,  0.70710678f },
            std::pair{ -1.0f,  0.0f },
            std::pair{ -0.70710678f, -0.70710678f },
            std::pair{  0.0f, -1.0f },
            std::pair{  0.70710678f, -0.70710678f },
        };

        bool IsUnderWater(RE::TESObjectCELL* cell, const RE::NiPoint3& pos, float floorZ) noexcept
        {
            if (!cell) {
                return false;
            }
            float waterZ = 0.0f;
            if (cell->GetWaterHeight(pos, waterZ)) {
                return floorZ < waterZ + 8.0f;
            }
            return false;
        }
    }

    RE::FormID SpaceIdOfCell(RE::TESObjectCELL* cell) noexcept
    {
        if (!cell) {
            return 0;
        }
        if (!cell->IsInteriorCell()) {
            if (const auto* ws = cell->GetRuntimeData().worldSpace) {
                return ws->GetFormID();
            }
        }
        return cell->GetFormID();
    }

    CellDetachInfo MakeCellDetachInfo(RE::TESObjectCELL* cell) noexcept
    {
        CellDetachInfo info{};
        if (!cell) {
            return info;
        }
        info.cellID = cell->GetFormID();
        info.spaceID = SpaceIdOfCell(cell);
        info.interior = cell->IsInteriorCell();
        if (!info.interior) {
            if (const auto* ext = cell->GetCoordinates()) {
                info.cellX = ext->cellX;
                info.cellY = ext->cellY;
            }
        }
        return info;
    }

    SurfaceScanner& SurfaceScanner::Get()
    {
        static SurfaceScanner instance;
        return instance;
    }

    std::uint32_t SurfaceScanner::ResolveCollisionFilter(RE::Actor* actor)
    {
        RE::CFilter filter{};
        if (!actor) {
            return 0;
        }
        if (auto* ctrl = actor->GetCharController()) {
            ctrl->GetCollisionFilterInfo(filter);
            if (filter.filter != 0) {
                return filter.filter;
            }
        }
        actor->GetCollisionFilterInfo(filter);
        return filter.filter;
    }

    bool SurfaceScanner::IsRefHazardOrFurniture(RE::TESObjectREFR* ref) noexcept
    {
        if (!ref) {
            return false;
        }
        auto* base = ref->GetBaseObject();
        if (!base) {
            return false;
        }
        const auto ft = base->GetFormType();
        if (ft == RE::FormType::Furniture ||
            ft == RE::FormType::Door ||
            ft == RE::FormType::Hazard ||
            ft == RE::FormType::Light ||
            ft == RE::FormType::IdleMarker ||
            ft == RE::FormType::NPC) {
            return true;
        }
        if (const char* edid = base->GetFormEditorID(); edid && *edid && IsBlacklistedName(edid)) {
            return true;
        }
        if (const char* name = base->GetName(); name && *name && IsBlacklistedName(name)) {
            return true;
        }
        if (const auto* model = skyrim_cast<RE::TESModel*>(base)) {
            if (const char* path = model->GetModel(); path && *path && IsBlacklistedName(path)) {
                return true;
            }
        }
        return false;
    }

    SurfaceScanner::RayHit SurfaceScanner::RayCastSolid(
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        const RE::NiPoint3& from,
        const RE::NiPoint3& to,
        bool allowTrees,
        int& rayCounter)
    {
        RayHit out{};
        if (!world) {
            return out;
        }
        const Math::Vec3 vFrom = Math::ToVec3(from);
        const Math::Vec3 vTo = Math::ToVec3(to);
        if (!Math::IsFinite(vFrom) || !Math::IsFinite(vTo)) {
            return out;
        }
        const Math::Vec3 delta = vTo - vFrom;
        const float totalLen = Math::Length(delta);
        if (totalLen <= Math::kEps) {
            return out;
        }
        const Math::Vec3 dir = delta * (1.0f / totalLen);
        const float scale = RE::bhkWorld::GetWorldScale();

        constexpr int kMaxPierceSteps = 4;
        RE::NiPoint3 curFrom = from;

        // bhkWorld::PickObject natively acquires worldLock for read; avoid double-locking it.
        for (int step = 0; step < kMaxPierceSteps; ++step) {
            const Math::Vec3 curDelta = vTo - Math::ToVec3(curFrom);
            if (Math::Dot(curDelta, dir) <= 2.0f) {
                break;
            }

            RE::bhkPickData pick{};
            pick.rayInput.from = RE::hkVector4(curFrom.x * scale, curFrom.y * scale, curFrom.z * scale, 0.0f);
            pick.rayInput.to = RE::hkVector4(to.x * scale, to.y * scale, to.z * scale, 0.0f);
            pick.rayInput.filterInfo.filter = filterInfo;
            pick.ray = pick.rayInput.to - pick.rayInput.from;
            ++rayCounter;

            if (!world->PickObject(pick) || !pick.rayOutput.HasHit() || !pick.rayOutput.rootCollidable) {
                break;
            }

            const float frac = std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f);
            const Math::Vec3 hitPt = Math::ToVec3(curFrom) + curDelta * frac;
            const auto layer = pick.rayOutput.rootCollidable->GetCollisionLayer();

            if (!IsSolidLayer(layer, allowTrees)) {
                if (!IsPiercableLayer(layer)) {
                    break;
                }
                curFrom = Math::ToNi(hitPt + dir * 2.5f);
                continue;
            }

            const auto& nq = pick.rayOutput.normal.quad.m128_f32;
            const Math::Vec3 rawNormal{ nq[0], nq[1], nq[2] };
            if (!Math::IsFinite(rawNormal) || Math::LengthSq(rawNormal) <= Math::kEps) {
                break;
            }

            out.hit = true;
            out.layer = layer;
            out.point = Math::ToNi(hitPt);
            out.normal = Math::ToNi(Math::SafeNormalize(rawNormal));
            out.distance = Math::Length(hitPt - vFrom);
            {
                RE::BSReadLockGuard lock(world->worldLock);
                out.ref = RE::TESHavokUtilities::FindCollidableRef(*pick.rayOutput.rootCollidable);
            }
            return out;
        }
        return out;
    }

    bool SurfaceScanner::IsRayClearCounted(
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        const RE::NiPoint3& from,
        const RE::NiPoint3& to,
        int& rayCounter)
    {
        return !RayCastSolid(world, filterInfo, from, to, true, rayCounter).hit;
    }

    bool SurfaceScanner::IsLineClear(
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        const RE::NiPoint3& from,
        const RE::NiPoint3& to)
    {
        int dummy = 0;
        return !RayCastSolid(world, filterInfo, from, to, true, dummy).hit;
    }

    SurfaceScanner::EditorRayHit SurfaceScanner::CastSolidRay(
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        const RE::NiPoint3& from,
        const RE::NiPoint3& to,
        bool allowTrees)
    {
        int dummy = 0;
        const RayHit rh = RayCastSolid(world, filterInfo, from, to, allowTrees, dummy);
        EditorRayHit out{};
        out.hit = rh.hit;
        out.point = rh.point;
        out.normal = rh.hit ? rh.normal : RE::NiPoint3{ 0.0f, 0.0f, 1.0f };
        out.distance = rh.distance;
        out.ref = rh.ref;
        return out;
    }

    void SurfaceScanner::Reset()
    {
        tileState_.clear();
        probeQueue_.clear();
        seedChildren_.clear();
        cooldownTimer_ = 0.0f;
        lastPlayerCell_ = 0;
        wasQueueBusy_ = false;
        lastSettledCell_ = 0;
        lastSettledAuto_ = -1;
        lastSettledPreset_ = -1;
        lastSettledLogMs_ = 0;

        std::scoped_lock lk(statsMutex_);
        rejected_.clear();
        hasRejected_.store(false, std::memory_order_relaxed);
        lastScanMs_ = 0.0;
        pendingProbes_ = 0;
        scannedTileCount_ = 0;
        rejectArray_.fill(0);
    }

    void SurfaceScanner::OnCellDetached(const CellDetachInfo& info)
    {
        if (info.interior) {
            std::erase_if(tileState_, [&info](const auto& kv) { return kv.first.spaceID == info.spaceID; });
            std::erase_if(probeQueue_, [&info](const ProbeTask& t) { return t.cellID == info.cellID; });
            return;
        }

        // Exterior: drop everything whose geometry lived inside this cell's 4096-unit bounds,
        // regardless of which cell happened to be the player's when the tile was queued.
        const float minX = static_cast<float>(info.cellX) * Math::kExteriorCellSize;
        const float minY = static_cast<float>(info.cellY) * Math::kExteriorCellSize;
        const float maxX = minX + Math::kExteriorCellSize;
        const float maxY = minY + Math::kExteriorCellSize;
        const auto inBounds = [&](float x, float y) {
            return x >= minX && x < maxX && y >= minY && y < maxY;
        };

        std::erase_if(tileState_, [&](const auto& kv) {
            if (kv.first.spaceID != info.spaceID) {
                return false;
            }
            return inBounds(
                (static_cast<float>(kv.first.tx) + 0.5f) * kTileSize,
                (static_cast<float>(kv.first.ty) + 0.5f) * kTileSize);
        });
        std::erase_if(probeQueue_, [&](const ProbeTask& t) {
            return t.cellID == info.cellID || inBounds(t.origin.x, t.origin.y);
        });
    }

    void SurfaceScanner::InvalidateTileAt(RE::FormID spaceID, const RE::NiPoint3& worldPos)
    {
        const std::int32_t tx = static_cast<std::int32_t>(std::floor(worldPos.x / kTileSize));
        const std::int32_t ty = static_cast<std::int32_t>(std::floor(worldPos.y / kTileSize));
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                tileState_.erase({ spaceID, tx + dx, ty + dy });
            }
        }
    }

    void SurfaceScanner::MarkTileDone(const ProbeTask& task)
    {
        if (!task.hasTile) {
            return;
        }
        if (const auto it = tileState_.find(task.tile); it != tileState_.end()) {
            it->second = true;
        }
    }

    void SurfaceScanner::ReleaseTile(const ProbeTask& task)
    {
        if (!task.hasTile) {
            return;
        }
        // Dropping any probe of a tile — the seed or one of its 8 children — reopens the
        // whole tile, so a later cooldown re-seeds it instead of leaving it half-probed.
        tileState_.erase(task.tile);
    }

    void SurfaceScanner::EnqueueObjectAnchor(RE::TESObjectCELL* cell, const RE::NiPoint3& pos, float approxHeight)
    {
        if (!cell || probeQueue_.size() >= kMaxQueueSize) {
            return;
        }
        const RE::FormID cellID = cell->GetFormID();
        // Probe from 8 surrounding offsets toward the anchor to catch standalone crates/rocks/parapets.
        // Floor Z is snapped via a downward ray when the probe executes (pivot Z may be object center).
        (void)approxHeight;
        const float ringDist = 72.0f;
        for (const auto& [dx, dy] : kDirections) {
            ProbeTask t{};
            t.cellID = cellID;
            t.origin = { pos.x - dx * ringDist, pos.y - dy * ringDist, pos.z };
            t.floorZ = pos.z;
            t.dirX = dx;
            t.dirY = dy;
            t.maxLen = ringDist + 48.0f;
            t.isFloorSeed = false;
            t.isAnchorProbe = true;
            probeQueue_.push_back(t);
        }
    }

    void SurfaceScanner::EnqueueTilesAround(RE::TESObjectCELL* cell, const RE::NiPoint3& center, const SettingsData& cfg)
    {
        if (!cell || probeQueue_.size() >= kMaxQueueSize) {
            return;
        }
        const RE::FormID cellID = cell->GetFormID();
        const RE::FormID spaceID = SpaceIdOfCell(cell);
        const int radiusTiles = std::clamp(static_cast<int>(std::ceil(cfg.scanRadius / kTileSize)), 2, 32);
        const std::int32_t cx = static_cast<std::int32_t>(std::floor(center.x / kTileSize));
        const std::int32_t cy = static_cast<std::int32_t>(std::floor(center.y / kTileSize));

        struct NewTile
        {
            std::int32_t tx;
            std::int32_t ty;
            float        distSq;
        };
        std::vector<NewTile> fresh;
        const float maxRSq = cfg.scanRadius * cfg.scanRadius;

        for (int dy = -radiusTiles; dy <= radiusTiles; ++dy) {
            for (int dx = -radiusTiles; dx <= radiusTiles; ++dx) {
                const float wx = (static_cast<float>(cx + dx) + 0.5f) * kTileSize;
                const float wy = (static_cast<float>(cy + dy) + 0.5f) * kTileSize;
                const float ddx = wx - center.x;
                const float ddy = wy - center.y;
                const float d2 = ddx * ddx + ddy * ddy;
                if (d2 > maxRSq) {
                    continue;
                }
                const TileKey key{ spaceID, cx + dx, cy + dy };
                if (tileState_.contains(key)) {
                    continue;
                }
                fresh.push_back({ cx + dx, cy + dy, d2 });
            }
        }

        if (fresh.empty()) {
            return;
        }
        // Only the nearest `batch` tiles matter; full ordering of the rest is wasted work.
        const std::size_t batch = std::min<std::size_t>(fresh.size(), 48);
        std::nth_element(
            fresh.begin(),
            fresh.begin() + static_cast<std::ptrdiff_t>(batch) - (batch > 0 ? 1 : 0),
            fresh.end(),
            [](const NewTile& a, const NewTile& b) { return a.distSq < b.distSq; });

        for (std::size_t i = 0; i < batch && probeQueue_.size() < kMaxQueueSize; ++i) {
            const auto& nt = fresh[i];
            ProbeTask seed{};
            seed.cellID = cellID;
            seed.origin = {
                (static_cast<float>(nt.tx) + 0.5f) * kTileSize,
                (static_cast<float>(nt.ty) + 0.5f) * kTileSize,
                center.z
            };
            seed.isFloorSeed = true;
            seed.hasTile = true;
            seed.tile = { spaceID, nt.tx, nt.ty };
            // Reserved, not scanned: the tile only becomes done once its probes have run.
            tileState_.emplace(seed.tile, false);
            probeQueue_.push_back(seed);
        }
    }

    void SurfaceScanner::RecordReject(
        MarkerKind kind,
        const RE::NiPoint3& pos,
        const RE::NiPoint3& normal,
        RejectReason reason,
        const SettingsData& cfg,
        const char* detail)
    {
        const auto idx = static_cast<std::size_t>(reason);
        std::scoped_lock lk(statsMutex_);
        if (idx < rejectArray_.size()) {
            ++rejectArray_[idx];
        }
        {
            RejectedProbe logged{};
            logged.kind = kind;
            logged.pos = pos;
            logged.normal = normal;
            logged.reason = RejectReasonName(reason);
            if (detail && *detail) {
                logged.detail = detail;
            }
            if (reason == RejectReason::kHazard && detail && *detail && hazardObjects_.size() < 128) {
                ++hazardObjects_[detail];
            }
            logged.timestampMs = NowMs();
            rejectLog_.push_back(logged);
            while (rejectLog_.size() > kRejectLogSize) {
                rejectLog_.pop_front();
            }
        }
        if (!cfg.debugDraw || !cfg.debugShowRejected) {
            return;
        }
        RejectedProbe rp{};
        rp.kind = kind;
        rp.pos = pos;
        rp.normal = normal;
        rp.reason = RejectReasonName(reason);
        rp.timestampMs = NowMs();
        rejected_.push_back(rp);
        while (rejected_.size() > kMaxRejectedEntries) {
            rejected_.pop_front();
        }
        hasRejected_.store(true, std::memory_order_relaxed);
    }

    void SurfaceScanner::PruneRejected(std::uint64_t nowMs)
    {
        if (!hasRejected_.load(std::memory_order_relaxed)) {
            return;
        }
        std::scoped_lock lk(statsMutex_);
        while (!rejected_.empty() && (nowMs - rejected_.front().timestampMs) > kRejectedTtlMs) {
            rejected_.pop_front();
        }
        if (rejected_.empty()) {
            hasRejected_.store(false, std::memory_order_relaxed);
        }
    }

    bool SurfaceScanner::ValidateNavMeshReachability(
        RE::TESObjectCELL* cell,
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        MarkerKind kind,
        const RE::NiPoint3& walkPt,
        const RE::NiPoint3& normal,
        const SettingsData& cfg,
        int& rayCounter,
        std::uint16_t* outNavFlags)
    {
        if (!cfg.requireNavMesh) {
            return true;
        }
        const auto nav = NavMeshValidator::Get().FindNearestPoint(cell, walkPt, walkPt.z, cfg.maxNavMeshDist, 42.0f);
        if (!nav.found) {
            RecordReject(kind, walkPt, normal, RejectReason::kNoNavMesh, cfg);
            return false;
        }
        if (outNavFlags) {
            *outNavFlags = nav.triangleFlags;
        }
        // Water, proven by measurement rather than by the header: in Whiterun every
        // spot standing in the brook carried 0x200 and none of the dry spots did.
        // CommonLibSSE leaves this bit unnamed, so the constant is ours.
        if ((nav.triangleFlags & kNavFlagWater) != 0) {
            RecordReject(kind, walkPt, normal, RejectReason::kWater, cfg, "navmesh water flag 0x200");
            return false;
        }
        if (nav.horizDist > 6.0f) {
            const RE::NiPoint3 from{ walkPt.x, walkPt.y, walkPt.z + 40.0f };
            const RE::NiPoint3 to{ nav.closestPt.x, nav.closestPt.y, nav.closestPt.z + 40.0f };
            if (!IsRayClearCounted(world, filterInfo, from, to, rayCounter)) {
                RecordReject(kind, walkPt, normal, RejectReason::kNavMeshBlocked, cfg);
                return false;
            }
        }
        return true;
    }

    bool SurfaceScanner::TryValidateSit(
        RE::TESObjectCELL* cell,
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        float floorZ,
        const RayHit& sideHit,
        const SettingsData& cfg,
        int& rayCounter,
        CandidateSpot& outSpot)
    {
        const Math::Vec3 sideN = Math::ToVec3(sideHit.normal);
        if (std::fabs(sideN.z) > 0.35f) {
            RecordReject(MarkerKind::kSit, sideHit.point, sideHit.normal, RejectReason::kSideSlope, cfg);
            return false;
        }
        if (IsRefHazardOrFurniture(sideHit.ref)) {
            RecordReject(MarkerKind::kSit, sideHit.point, sideHit.normal, RejectReason::kHazard, cfg, DescribeRef(sideHit.ref).c_str());
            return false;
        }

        const Math::Vec3 outN = Math::SafeNormalize({ sideN.x, sideN.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
        const Math::Vec3 tangent{ -outN.y, outN.x, 0.0f };
        const Math::Vec3 hitP = Math::ToVec3(sideHit.point);
        const Math::Vec3 seatCenter = hitP - outN * cfg.seatEdgeInset;

        const float castTop = floorZ + cfg.maxSitHeight + 24.0f;
        const float castBot = floorZ + 4.0f;

        const RayHit topHit = RayCastSolid(
            world, filterInfo,
            { seatCenter.x, seatCenter.y, castTop },
            { seatCenter.x, seatCenter.y, castBot },
            false, rayCounter);
        if (!topHit.hit) {
            RecordReject(MarkerKind::kSit, Math::ToNi(seatCenter), sideHit.normal, RejectReason::kNoTop, cfg);
            return false;
        }
        if (IsRefHazardOrFurniture(topHit.ref)) {
            RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kHazard, cfg, DescribeRef(topHit.ref).c_str());
            return false;
        }
        // A work surface whose own model carries the tools: the smith's bench has
        // its press modelled into the nif, so no separate reference exists to find.
        if (auto* topBase = topHit.ref ? topHit.ref->GetBaseObject() : nullptr) {
            const char* edid = topBase->GetFormEditorID();
            const char* model = nullptr;
            if (const auto* m = skyrim_cast<RE::TESModel*>(topBase)) {
                model = m->GetModel();
            }
            if ((edid && *edid && IsClutteredSeatModel(edid)) ||
                (model && *model && IsClutteredSeatModel(model))) {
                RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kCluttered, cfg,
                    DescribeRef(topHit.ref).c_str());
                return false;
            }
        }

        // A ladder on the upper floor of a tavern offered a seat with nothing to sit
        // on. Judged by the shape of what the ray landed on, not by its name, so the
        // rule holds for the ladders and poles of other mods too.
        if (auto* topBase = topHit.ref ? topHit.ref->GetBaseObject() : nullptr) {
            const auto& bd = topBase->boundData;
            const float sc = std::clamp(topHit.ref->GetScale(), 0.05f, 10.0f);
            if (IsThinTallSupport(
                    static_cast<float>(bd.boundMax.x - bd.boundMin.x) * sc,
                    static_cast<float>(bd.boundMax.y - bd.boundMin.y) * sc,
                    static_cast<float>(bd.boundMax.z - bd.boundMin.z) * sc)) {
                RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kUneven, cfg,
                    DescribeRef(topHit.ref).c_str());
                return false;
            }
        }

        const float seatH = topHit.point.z - floorZ;
        if (seatH < cfg.minSitHeight || seatH > cfg.maxSitHeight) {
            RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kHeight, cfg);
            return false;
        }

        const float minTopNz = std::cos(cfg.maxSeatSlopeDeg * Math::kDegToRad);
        if (topHit.normal.z < minTopNz) {
            RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kSlope, cfg);
            return false;
        }

        // Early zero-ray spacing/vanilla/door rejection before expensive companion & headroom probes.
        const RE::NiPoint3 markerPos{
            seatCenter.x,
            seatCenter.y,
            Math::SitMarkerZ(topHit.point.z, cfg.seatZOffset)
        };
        std::uint16_t navFlags = 0;
        const char* filterReason = nullptr;
        std::string filterDetail;
        if (!MarkerManager::Get().IsSpotAllowed(cell, markerPos, topHit.point, MarkerKind::kSit, Math::HeadingYawFromDir(outN.x, outN.y),
                topHit.ref ? topHit.ref->GetFormID() : 0, cfg, filterReason, &filterDetail)) {
            RecordReject(MarkerKind::kSit, topHit.point, sideHit.normal, MapFilterReason(filterReason), cfg,
                filterDetail.empty() ? filterReason : filterDetail.c_str());
            return false;
        }

        // Approach floor & NavMesh reachability before companion/headroom rays.
        const Math::Vec3 approach = hitP + outN * 36.0f;
        const RayHit appFloor = RayCastSolid(
            world, filterInfo,
            { approach.x, approach.y, floorZ + 32.0f },
            { approach.x, approach.y, floorZ - 24.0f },
            false, rayCounter);
        if (!appFloor.hit || std::fabs(appFloor.point.z - floorZ) > 14.0f || appFloor.normal.z < 0.85f) {
            RecordReject(MarkerKind::kSit, Math::ToNi(approach), sideHit.normal, RejectReason::kNoApproach, cfg);
            return false;
        }
        if (IsUnderWater(cell, appFloor.point, appFloor.point.z)) {
            RecordReject(MarkerKind::kSit, appFloor.point, appFloor.normal, RejectReason::kWater, cfg);
            return false;
        }
        if (!ValidateNavMeshReachability(cell, world, filterInfo, MarkerKind::kSit, appFloor.point, sideHit.normal, cfg, rayCounter, &navFlags)) {
            return false;
        }

        // 3 companion surface probes: +-12 laterally, -6 deeper inward (fits barrels, small crates & ledges).
        const std::array<Math::Vec3, 3> companions{
            seatCenter + tangent * 12.0f,
            seatCenter - tangent * 12.0f,
            seatCenter - outN * 6.0f
        };
        // Is there anything at all behind the seat? A stair tread backs onto the next
        // riser, a barrel onto its own side; a ladder rung backs onto the open stairwell.
        // Any hit passes, at any height: this only asks whether the seat has a back at
        // all, so it cannot cost the walkway seats that pass today.
        {
            const Math::Vec3 behind = seatCenter - outN * 16.0f;
            const RayHit bh = RayCastSolid(
                world, filterInfo,
                { behind.x, behind.y, topHit.point.z + 20.0f },
                { behind.x, behind.y, topHit.point.z - 40.0f },
                false, rayCounter);
            if (!bh.hit) {
                RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kUneven, cfg,
                    "nothing behind the seat");
                return false;
            }
        }

        for (const auto& cp : companions) {
            const RayHit ch = RayCastSolid(
                world, filterInfo,
                { cp.x, cp.y, topHit.point.z + 18.0f },
                { cp.x, cp.y, topHit.point.z - 16.0f },
                false, rayCounter);
            if (!ch.hit || std::fabs(ch.point.z - topHit.point.z) > 6.5f || ch.normal.z < minTopNz) {
                RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kUneven, cfg);
                return false;
            }
        }

        // Headroom check above seat center and shoulders.
        const std::array<Math::Vec3, 3> headPts{
            Math::Vec3{ seatCenter.x, seatCenter.y, topHit.point.z + 8.0f },
            Math::Vec3{ seatCenter.x + tangent.x * 12.0f, seatCenter.y + tangent.y * 12.0f, topHit.point.z + 8.0f },
            Math::Vec3{ seatCenter.x - tangent.x * 12.0f, seatCenter.y - tangent.y * 12.0f, topHit.point.z + 8.0f }
        };
        for (const auto& hp : headPts) {
            if (!IsRayClearCounted(world, filterInfo, Math::ToNi(hp), { hp.x, hp.y, topHit.point.z + cfg.minHeadroom }, rayCounter)) {
                RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kHeadroom, cfg);
                return false;
            }
        }

        // A seat hanging on the side edge of the top tread of a steep open stair. It
        // passes the ladder rule (a stair is not thin) and the one behind the seat (a
        // landing is behind it), so it is measured instead: floor under both feet,
        // the seat present across its own width, and ground that does not fall away.
        {
            auto probeZ = [&](float fwdOff, float sideOff, float fromAbove, float toBelow) {
                const Math::Vec3 at = Math::Vec3{ markerPos.x, markerPos.y, 0.0f } +
                                      outN * fwdOff + tangent * sideOff;
                const RayHit h = RayCastSolid(
                    world, filterInfo,
                    { at.x, at.y, markerPos.z + fromAbove },
                    { at.x, at.y, markerPos.z - toBelow },
                    false, rayCounter);
                return h.hit ? (h.point.z - markerPos.z) : kNoSurface;
            };

            SeatFooting footing{};
            footing.floorLeft = probeZ(36.0f, -20.0f, 40.0f, 240.0f);
            footing.floorRight = probeZ(36.0f, 20.0f, 40.0f, 240.0f);
            footing.seatLeft = probeZ(8.0f, -12.0f, 60.0f, 240.0f);
            footing.seatRight = probeZ(8.0f, 12.0f, 60.0f, 240.0f);
            footing.seatCentre = topHit.point.z - markerPos.z;
            footing.floorNear = probeZ(36.0f, 0.0f, 40.0f, 240.0f);
            footing.floorFar = probeZ(96.0f, 0.0f, 40.0f, 240.0f);
            // Nothing at all far ahead is open air, not a drop to measure; the
            // approach test above has already vouched for the ground nearby.
            if (footing.floorFar == kNoSurface) {
                footing.floorFar = footing.floorNear;
            }
            if (const char* fault = SeatFootingFault(footing)) {
                RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kUneven, cfg, fault);
                return false;
            }
        }

        // Is the sitter's back inside a post? Four seats in Solitude stood on the
        // stone plinth of a thick wooden post, and the headroom rays go straight up
        // past it. Horizontal rays at torso and shoulder height find it. A hit well
        // behind the marker is only a back rest and is welcome; a hit from just
        // behind the spine forward is the sitter's own chest in the wood.
        {
            constexpr float kFrontLimit = 16.0f;   // ahead of the marker
            constexpr float kBackLimit = -8.0f;    // and just behind it
            for (const float h : { 50.0f, 72.0f }) {
                for (const float sideOff : { -10.0f, 0.0f, 10.0f }) {
                    const Math::Vec3 at = Math::Vec3{ markerPos.x, markerPos.y, markerPos.z + h } +
                                          tangent * sideOff;
                    const Math::Vec3 rayFrom = at + outN * 30.0f;
                    const Math::Vec3 rayTo = at - outN * 30.0f;
                    const RayHit th = RayCastSolid(
                        world, filterInfo, Math::ToNi(rayFrom), Math::ToNi(rayTo), false, rayCounter);
                    if (!th.hit) {
                        continue;
                    }
                    const float fwd = (th.point.x - markerPos.x) * outN.x +
                                      (th.point.y - markerPos.y) * outN.y;
                    if (fwd <= kFrontLimit && fwd >= kBackLimit) {
                        RecordReject(MarkerKind::kSit, topHit.point, topHit.normal, RejectReason::kBlocked, cfg,
                            "solid at torso height where the sitter would be");
                        return false;
                    }
                }
            }
        }

        const Math::Vec3 kneeFrom{ approach.x, approach.y, floorZ + 28.0f };
        const Math::Vec3 kneeTo = hitP + outN * 8.0f + Math::Vec3{ 0.0f, 0.0f, floorZ + 28.0f - hitP.z };
        const Math::Vec3 chestFrom{ approach.x, approach.y, floorZ + 68.0f };
        const Math::Vec3 chestTo = hitP + outN * 8.0f + Math::Vec3{ 0.0f, 0.0f, floorZ + 68.0f - hitP.z };
        if (!IsRayClearCounted(world, filterInfo, Math::ToNi(kneeFrom), Math::ToNi(kneeTo), rayCounter) ||
            !IsRayClearCounted(world, filterInfo, Math::ToNi(chestFrom), Math::ToNi(chestTo), rayCounter)) {
            RecordReject(MarkerKind::kSit, topHit.point, sideHit.normal, RejectReason::kBlocked, cfg);
            return false;
        }

        FillHitInfo(outSpot, topHit.ref);
        outSpot.kind = MarkerKind::kSit;
        outSpot.navFlags = navFlags;
        outSpot.markerPos = markerPos;
        outSpot.yaw = Math::HeadingYawFromDir(outN.x, outN.y);
        outSpot.surfacePt = topHit.point;
        outSpot.normal = Math::ToNi(outN);
        outSpot.surfaceHeight = seatH;
        outSpot.floorZ = appFloor.point.z;
        return true;
    }

    bool SurfaceScanner::TryValidateWallLean(
        RE::TESObjectCELL* cell,
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        float floorZ,
        const RayHit& wallHit,
        const SettingsData& cfg,
        int& rayCounter,
        CandidateSpot& outSpot)
    {
        const Math::Vec3 wn = Math::ToVec3(wallHit.normal);
        const float maxNz = std::sin(cfg.maxWallTiltDeg * Math::kDegToRad);
        if (std::fabs(wn.z) > maxNz) {
            RecordReject(MarkerKind::kWallLean, wallHit.point, wallHit.normal, RejectReason::kTilt, cfg);
            return false;
        }
        if (IsRefHazardOrFurniture(wallHit.ref)) {
            RecordReject(MarkerKind::kWallLean, wallHit.point, wallHit.normal, RejectReason::kHazard, cfg, DescribeRef(wallHit.ref).c_str());
            return false;
        }
        if (auto* wallBase = wallHit.ref ? wallHit.ref->GetBaseObject() : nullptr) {
            if (IsWallUnsuitableFormType(static_cast<std::uint8_t>(wallBase->GetFormType()))) {
                RecordReject(MarkerKind::kWallLean, wallHit.point, wallHit.normal, RejectReason::kHazard, cfg, DescribeRef(wallHit.ref).c_str());
                return false;
            }
        }

        const Math::Vec3 outN = Math::SafeNormalize({ wn.x, wn.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
        const Math::Vec3 tangent{ -outN.y, outN.x, 0.0f };
        const Math::Vec3 hitP = Math::ToVec3(wallHit.point);

        // Standing floor + early zero-ray spacing/vanilla/door & NavMesh checks.
        const Math::Vec3 stand = hitP + outN * cfg.wallStandOffset;
        const RayHit stFloor = RayCastSolid(
            world, filterInfo,
            { stand.x, stand.y, floorZ + 30.0f },
            { stand.x, stand.y, floorZ - 24.0f },
            false, rayCounter);
        if (!stFloor.hit || stFloor.normal.z < 0.88f || std::fabs(stFloor.point.z - floorZ) > 12.0f) {
            RecordReject(MarkerKind::kWallLean, Math::ToNi(stand), wallHit.normal, RejectReason::kNoFloor, cfg);
            return false;
        }
        if (IsUnderWater(cell, stFloor.point, stFloor.point.z)) {
            RecordReject(MarkerKind::kWallLean, stFloor.point, stFloor.normal, RejectReason::kWater, cfg);
            return false;
        }

        const RE::NiPoint3 markerPos{ stand.x, stand.y, stFloor.point.z };
        std::uint16_t navFlags = 0;
        const char* filterReason = nullptr;
        std::string filterDetail;
        if (!MarkerManager::Get().IsSpotAllowed(cell, markerPos, wallHit.point, MarkerKind::kWallLean, Math::HeadingYawFromDir(outN.x, outN.y),
                wallHit.ref ? wallHit.ref->GetFormID() : 0, cfg, filterReason, &filterDetail)) {
            RecordReject(MarkerKind::kWallLean, wallHit.point, wallHit.normal, MapFilterReason(filterReason), cfg,
                filterDetail.empty() ? filterReason : filterDetail.c_str());
            return false;
        }
        if (!ValidateNavMeshReachability(cell, world, filterInfo, MarkerKind::kWallLean, stFloor.point, wallHit.normal, cfg, rayCounter, &navFlags)) {
            return false;
        }

        // Continuity probes: vertical (30, 110), lateral (+-18 at 72), and the four
        // corners (+-18 at 30 and 110). A diagonal truss beam over open air passes
        // the cross pattern but misses at least two corners, while solid walls and
        // wide pillars hit all eight.
        const bool isTree = (wallHit.layer == RE::COL_LAYER::kTrees);
        const std::array<Math::Vec3, 8> probes = {
            Math::Vec3{ hitP.x, hitP.y, floorZ + 30.0f },
            Math::Vec3{ hitP.x, hitP.y, floorZ + 110.0f },
            Math::Vec3{ hitP.x + tangent.x * 18.0f, hitP.y + tangent.y * 18.0f, floorZ + 72.0f },
            Math::Vec3{ hitP.x - tangent.x * 18.0f, hitP.y - tangent.y * 18.0f, floorZ + 72.0f },
            Math::Vec3{ hitP.x + tangent.x * 18.0f, hitP.y + tangent.y * 18.0f, floorZ + 30.0f },
            Math::Vec3{ hitP.x - tangent.x * 18.0f, hitP.y - tangent.y * 18.0f, floorZ + 30.0f },
            Math::Vec3{ hitP.x + tangent.x * 18.0f, hitP.y + tangent.y * 18.0f, floorZ + 110.0f },
            Math::Vec3{ hitP.x - tangent.x * 18.0f, hitP.y - tangent.y * 18.0f, floorZ + 110.0f },
        };
        const std::size_t probeCount = isTree ? 2 : 8;  // round tree trunks curve laterally
        for (std::size_t i = 0; i < probeCount; ++i) {
            const Math::Vec3 pFrom = probes[i] + outN * 26.0f;
            const Math::Vec3 pTo = probes[i] - outN * 18.0f;
            const RayHit ch = RayCastSolid(world, filterInfo, Math::ToNi(pFrom), Math::ToNi(pTo), cfg.allowTreeLean, rayCounter);
            if (!ch.hit || std::fabs(ch.distance - 26.0f) > 9.0f || Math::AngleDegBetween(Math::ToVec3(ch.normal), outN) > 18.0f) {
                RecordReject(MarkerKind::kWallLean, wallHit.point, wallHit.normal, RejectReason::kUnevenWall, cfg);
                return false;
            }
        }

        for (const float side : { -16.0f, 16.0f }) {
            const RayHit sf = RayCastSolid(
                world, filterInfo,
                { stand.x + tangent.x * side, stand.y + tangent.y * side, stFloor.point.z + 24.0f },
                { stand.x + tangent.x * side, stand.y + tangent.y * side, stFloor.point.z - 20.0f },
                false, rayCounter);
            if (!sf.hit || std::fabs(sf.point.z - stFloor.point.z) > 14.0f) {
                RecordReject(MarkerKind::kWallLean, Math::ToNi(stand), wallHit.normal, RejectReason::kLedgeDrop, cfg);
                return false;
            }
        }

        // Headroom and anti-bottleneck forward passage clearance.
        if (!IsRayClearCounted(world, filterInfo, { stand.x, stand.y, stFloor.point.z + 12.0f }, { stand.x, stand.y, stFloor.point.z + 118.0f }, rayCounter)) {
            RecordReject(MarkerKind::kWallLean, Math::ToNi(stand), wallHit.normal, RejectReason::kHeadroom, cfg);
            return false;
        }
        const Math::Vec3 passFrom{ stand.x, stand.y, stFloor.point.z + 65.0f };
        const Math::Vec3 passTo = passFrom + outN * cfg.minPassageClearance;
        if (!IsRayClearCounted(world, filterInfo, Math::ToNi(passFrom), Math::ToNi(passTo), rayCounter)) {
            RecordReject(MarkerKind::kWallLean, Math::ToNi(stand), wallHit.normal, RejectReason::kNarrow, cfg);
            return false;
        }

        FillHitInfo(outSpot, wallHit.ref);
        outSpot.kind = MarkerKind::kWallLean;
        outSpot.navFlags = navFlags;
        outSpot.markerPos = markerPos;
        outSpot.yaw = Math::HeadingYawFromDir(outN.x, outN.y);
        outSpot.surfacePt = { hitP.x, hitP.y, stFloor.point.z + 58.0f };
        outSpot.normal = Math::ToNi(outN);
        outSpot.surfaceHeight = 0.0f;
        outSpot.floorZ = stFloor.point.z;
        return true;
    }

    bool SurfaceScanner::TryValidateRailLean(
        RE::TESObjectCELL* cell,
        RE::bhkWorld* world,
        std::uint32_t filterInfo,
        float floorZ,
        const RayHit& railHit,
        const SettingsData& cfg,
        int& rayCounter,
        CandidateSpot& outSpot)
    {
        const Math::Vec3 rn = Math::ToVec3(railHit.normal);
        if (std::fabs(rn.z) > 0.25f) {
            RecordReject(MarkerKind::kRailLean, railHit.point, railHit.normal, RejectReason::kTilt, cfg);
            return false;
        }
        if (IsRefHazardOrFurniture(railHit.ref)) {
            RecordReject(MarkerKind::kRailLean, railHit.point, railHit.normal, RejectReason::kHazard, cfg, DescribeRef(railHit.ref).c_str());
            return false;
        }
        // A heap of logs has a top edge at about the right height and air behind it,
        // so the probes below are satisfied; it is simply not something to put your
        // hands on.
        if (auto* railBase = railHit.ref ? railHit.ref->GetBaseObject() : nullptr) {
            const char* edid = railBase->GetFormEditorID();
            const char* model = nullptr;
            if (const auto* m = skyrim_cast<RE::TESModel*>(railBase)) {
                model = m->GetModel();
            }
            if ((edid && *edid && IsPoorHandrailModel(edid)) ||
                (model && *model && IsPoorHandrailModel(model))) {
                RecordReject(MarkerKind::kRailLean, railHit.point, railHit.normal, RejectReason::kHazard, cfg,
                    DescribeRef(railHit.ref).c_str());
                return false;
            }
        }
        // A rail is a long narrow top edge with empty space behind it. A barrel or
        // a chest of drawers satisfies every probe below - flat top at the right
        // height, air behind - so it has to be ruled out by what it is.
        if (IsBulkyOrContainerRef(railHit.ref)) {
            RecordReject(MarkerKind::kRailLean, railHit.point, railHit.normal, RejectReason::kBulky, cfg);
            return false;
        }

        const Math::Vec3 outN = Math::SafeNormalize({ rn.x, rn.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
        const Math::Vec3 tangent{ -outN.y, outN.x, 0.0f };
        const Math::Vec3 hitP = Math::ToVec3(railHit.point);

        // Rail top height probe (1 ray before expensive over-wall/lateral checks).
        const Math::Vec3 topProbe = hitP - outN * 10.0f;
        const RayHit topHit = RayCastSolid(
            world, filterInfo,
            { topProbe.x, topProbe.y, floorZ + cfg.maxRailHeight + 16.0f },
            { topProbe.x, topProbe.y, floorZ + cfg.minRailHeight - 10.0f },
            false, rayCounter);
        if (!topHit.hit) {
            RecordReject(MarkerKind::kRailLean, Math::ToNi(topProbe), railHit.normal, RejectReason::kNoRailTop, cfg);
            return false;
        }
        const float railH = topHit.point.z - floorZ;
        if (railH < cfg.minRailHeight || railH > cfg.maxRailHeight) {
            RecordReject(MarkerKind::kRailLean, topHit.point, railHit.normal, RejectReason::kHeight, cfg);
            return false;
        }

        // Standing floor + early spacing/vanilla/door & NavMesh checks.
        const Math::Vec3 stand = hitP + outN * cfg.railStandOffset;
        const RayHit stFloor = RayCastSolid(
            world, filterInfo,
            { stand.x, stand.y, floorZ + 30.0f },
            { stand.x, stand.y, floorZ - 24.0f },
            false, rayCounter);
        if (!stFloor.hit || stFloor.normal.z < 0.88f || std::fabs(stFloor.point.z - floorZ) > 12.0f) {
            RecordReject(MarkerKind::kRailLean, Math::ToNi(stand), railHit.normal, RejectReason::kNoFloor, cfg);
            return false;
        }
        if (IsUnderWater(cell, stFloor.point, stFloor.point.z)) {
            RecordReject(MarkerKind::kRailLean, stFloor.point, stFloor.normal, RejectReason::kWater, cfg);
            return false;
        }

        const RE::NiPoint3 markerPos{ stand.x, stand.y, stFloor.point.z };
        std::uint16_t navFlags = 0;
        const char* filterReason = nullptr;
        std::string filterDetail;
        if (!MarkerManager::Get().IsSpotAllowed(cell, markerPos, topHit.point, MarkerKind::kRailLean, Math::HeadingYawFromDir(outN.x, outN.y),
                topHit.ref ? topHit.ref->GetFormID() : 0, cfg, filterReason, &filterDetail)) {
            RecordReject(MarkerKind::kRailLean, topHit.point, railHit.normal, MapFilterReason(filterReason), cfg,
                filterDetail.empty() ? filterReason : filterDetail.c_str());
            return false;
        }
        if (!ValidateNavMeshReachability(cell, world, filterInfo, MarkerKind::kRailLean, stFloor.point, railHit.normal, cfg, rayCounter, &navFlags)) {
            return false;
        }

        // Open space across the top of the rail (distinguishes waist-high railing from full wall).
        for (const float dz : { cfg.maxRailHeight + 14.0f, cfg.maxRailHeight + 38.0f }) {
            const Math::Vec3 overFrom{ hitP.x + outN.x * 10.0f, hitP.y + outN.y * 10.0f, floorZ + dz };
            const Math::Vec3 overTo{ hitP.x - outN.x * 52.0f, hitP.y - outN.y * 52.0f, floorZ + dz };
            if (!IsRayClearCounted(world, filterInfo, Math::ToNi(overFrom), Math::ToNi(overTo), rayCounter)) {
                RecordReject(MarkerKind::kRailLean, railHit.point, railHit.normal, RejectReason::kSolidWall, cfg);
                return false;
            }
        }

        // Lateral rail continuity (+-18) and top levelness (rejects sloping stair parapets).
        for (const float side : { -18.0f, 18.0f }) {
            const Math::Vec3 lp = hitP + tangent * side;
            const RayHit lh = RayCastSolid(
                world, filterInfo,
                { lp.x + outN.x * 22.0f, lp.y + outN.y * 22.0f, floorZ + std::min(railH - 8.0f, 48.0f) },
                { lp.x - outN.x * 14.0f, lp.y - outN.y * 14.0f, floorZ + std::min(railH - 8.0f, 48.0f) },
                false, rayCounter);
            if (!lh.hit || std::fabs(lh.distance - 22.0f) > 10.0f) {
                RecordReject(MarkerKind::kRailLean, topHit.point, railHit.normal, RejectReason::kShortRail, cfg);
                return false;
            }
            const Math::Vec3 sideTopProbe = lp - outN * 10.0f;
            const RayHit sideTop = RayCastSolid(
                world, filterInfo,
                { sideTopProbe.x, sideTopProbe.y, floorZ + cfg.maxRailHeight + 16.0f },
                { sideTopProbe.x, sideTopProbe.y, floorZ + cfg.minRailHeight - 10.0f },
                false, rayCounter);
            if (!sideTop.hit || std::fabs(sideTop.point.z - topHit.point.z) > 8.0f) {
                RecordReject(MarkerKind::kRailLean, topHit.point, railHit.normal, RejectReason::kTilt, cfg);
                return false;
            }
        }

        if (!IsRayClearCounted(world, filterInfo, { stand.x, stand.y, stFloor.point.z + 12.0f }, { stand.x, stand.y, stFloor.point.z + 118.0f }, rayCounter)) {
            RecordReject(MarkerKind::kRailLean, Math::ToNi(stand), railHit.normal, RejectReason::kHeadroom, cfg);
            return false;
        }
        const Math::Vec3 passFrom{ stand.x, stand.y, stFloor.point.z + 65.0f };
        const Math::Vec3 passTo = passFrom + outN * cfg.minPassageClearance;
        if (!IsRayClearCounted(world, filterInfo, Math::ToNi(passFrom), Math::ToNi(passTo), rayCounter)) {
            RecordReject(MarkerKind::kRailLean, Math::ToNi(stand), railHit.normal, RejectReason::kNarrow, cfg);
            return false;
        }

        FillHitInfo(outSpot, topHit.ref);
        outSpot.kind = MarkerKind::kRailLean;
        outSpot.navFlags = navFlags;
        outSpot.markerPos = markerPos;
        outSpot.yaw = Math::HeadingYawFromDir(outN.x, outN.y);
        outSpot.surfacePt = topHit.point;
        outSpot.normal = Math::ToNi(outN);
        outSpot.surfaceHeight = railH;
        outSpot.floorZ = stFloor.point.z;
        return true;
    }

    void SurfaceScanner::Update(float dtSec, const SettingsData& cfg)
    {
        if (!cfg.enabled || (!cfg.enableSit && !cfg.enableWallLean && !cfg.enableRailLean)) {
            return;
        }
        if (cfg.placementMode == PlacementMode::kManualOnly) {
            return;
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        if (!cell || !cell->IsAttached()) {
            return;
        }
        const bool isInt = cell->IsInteriorCell();
        if ((isInt && !cfg.allowInteriors) || (!isInt && !cfg.allowExteriors)) {
            return;
        }
        auto* world = cell->GetbhkWorld();
        if (!world) {
            return;
        }

        const RE::FormID cellID = cell->GetFormID();
        if (cellID != lastPlayerCell_) {
            lastPlayerCell_ = cellID;
            // Zeroing the cooldown makes the branch below run this same frame, and
            // that branch refreshes the cell caches - no second call needed here.
            cooldownTimer_ = 0.0f;
        }

        cooldownTimer_ -= dtSec;
        if (cooldownTimer_ <= 0.0f) {
            cooldownTimer_ = std::max(cfg.scanCooldownSec, 0.05f);
            EnqueueTilesAround(cell, player->GetPosition(), cfg);
            MarkerManager::Get().EnsureNearbyCellCaches(cell, player->GetPosition(), cfg.scanRadius, this);
        }

        PruneRejected(NowMs());
        if (probeQueue_.empty()) {
            if (wasQueueBusy_) {
                wasQueueBusy_ = false;
                if (cfg.debugLog) {
                    const int autoCount = MarkerManager::Get().CountAutoInCell(cellID);
                    const int presetCount = MarkerManager::Get().CountPresetInCell(cellID);
                    const std::uint64_t nowMs = NowMs();
                    const bool changed = (cellID != lastSettledCell_) ||
                                         (autoCount != lastSettledAuto_) ||
                                         (presetCount != lastSettledPreset_) ||
                                         ((nowMs - lastSettledLogMs_) >= 15000ULL);
                    if (changed) {
                        lastSettledCell_ = cellID;
                        lastSettledAuto_ = autoCount;
                        lastSettledPreset_ = presetCount;
                        lastSettledLogMs_ = nowMs;
                        std::vector<std::pair<const char*, int>> top;
                        {
                            std::scoped_lock lk(statsMutex_);
                            for (std::size_t i = 0; i < rejectArray_.size(); ++i) {
                                if (rejectArray_[i] > 0) {
                                    top.emplace_back(RejectReasonName(static_cast<RejectReason>(i)), rejectArray_[i]);
                                }
                            }
                        }
                        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                        std::string rejStr;
                        for (std::size_t i = 0; i < top.size() && i < 4; ++i) {
                            if (!rejStr.empty()) rejStr += ", ";
                            rejStr += std::format("{}={}", top[i].first, top[i].second);
                        }
                        logger::info(
                            "[Scanner] Cell 0x{:08X} settled: autoMarkers={} presetMarkers={} tiles={} topRejects=[{}]",
                            cellID,
                            autoCount,
                            presetCount,
                            tileState_.size(),
                            rejStr);
                    }
                }
            }
            return;
        }
        wasQueueBusy_ = true;

        const auto t0 = std::chrono::steady_clock::now();
        const std::uint32_t filter = ResolveCollisionFilter(player);
        const RE::NiPoint3 playerPos = player->GetPosition();
        const float maxRSq = cfg.scanRadius * cfg.scanRadius;
        int raysUsed = 0;

        // A validation chain is never cut in half: it only starts when the frame still has
        // room for its worst case, otherwise the probe is re-queued and resumed next frame.
        // `raysUsed == 0` always grants a start so a tiny budget cannot stall the queue.
        const int budget = cfg.rayBudgetPerFrame;
        const auto hasRoomFor = [&](int need) noexcept {
            return raysUsed == 0 || (raysUsed + need) <= budget;
        };

        while (!probeQueue_.empty() && raysUsed < budget) {
            if (!MarkerManager::Get().CanAcceptOrEvict(cell, playerPos, cfg)) {
                break;
            }
            ProbeTask task = probeQueue_.front();
            probeQueue_.pop_front();

            // In exteriors allow neighbor-cell object anchors across the 4096-unit seam.
            if (isInt && task.cellID != cellID) {
                ReleaseTile(task);
                continue;
            }
            const float dxp = task.origin.x - playerPos.x;
            const float dyp = task.origin.y - playerPos.y;
            if ((dxp * dxp + dyp * dyp) > maxRSq * 1.44f) {
                // Player walked away while this probe waited: let the tile be retried later
                // instead of leaving a permanent hole in coverage.
                ReleaseTile(task);
                continue;
            }

            if (task.isFloorSeed && task.dirX == 0.0f && task.dirY == 0.0f) {
                // Discover floor Z at this tile center, then expand into 8 horizontal rays.
                // Tighter upward cast in interiors avoids hitting upper floors / ceiling beams.
                const float upCast = isInt ? 85.0f : 180.0f;
                const float dnCast = isInt ? 160.0f : 260.0f;
                const RayHit fHit = RayCastSolid(
                    world, filter,
                    { task.origin.x, task.origin.y, task.origin.z + upCast },
                    { task.origin.x, task.origin.y, task.origin.z - dnCast },
                    false, raysUsed);
                if (!fHit.hit || fHit.normal.z < 0.85f || IsUnderWater(cell, fHit.point, fHit.point.z)) {
                    // No usable floor here: the tile is settled, do not retry it.
                    MarkTileDone(task);
                    continue;
                }

                // Build the 8 directional children first; the tile is only marked done when
                // every one of them made it into the queue.
                seedChildren_.clear();
                for (const auto& [dx, dy] : kDirections) {
                    ProbeTask h{};
                    h.cellID = cellID;
                    h.origin = fHit.point;
                    h.floorZ = fHit.point.z;
                    h.dirX = dx;
                    h.dirY = dy;
                    h.maxLen = 115.0f;
                    h.isFloorSeed = false;
                    h.hasTile = task.hasTile;
                    h.tile = task.tile;
                    seedChildren_.push_back(h);
                }
                if (probeQueue_.size() + seedChildren_.size() > kMaxQueueSize) {
                    ReleaseTile(task);  // queue is full, retry the whole tile later
                    continue;
                }
                for (const auto& h : seedChildren_) {
                    probeQueue_.push_back(h);
                }
                MarkTileDone(task);
                continue;
            }

            float fz = task.floorZ;
            if (task.isAnchorProbe) {
                const RayHit snap = RayCastSolid(
                    world, filter,
                    { task.origin.x, task.origin.y, task.origin.z + 52.0f },
                    { task.origin.x, task.origin.y, task.origin.z - 72.0f },
                    false, raysUsed);
                if (!snap.hit || snap.normal.z < 0.85f || IsUnderWater(cell, snap.point, snap.point.z)) {
                    continue;
                }
                fz = snap.point.z;
            }

            // Sit probe at low height (+28)
            if (cfg.enableSit && (task.doneStages & kStageSit) == 0) {
                if (!hasRoomFor(1 + kSitChainRays)) {
                    probeQueue_.push_front(std::move(task));
                    break;
                }
                task.doneStages |= kStageSit;
                const RayHit sitSide = RayCastSolid(
                    world, filter,
                    { task.origin.x, task.origin.y, fz + 28.0f },
                    { task.origin.x + task.dirX * task.maxLen, task.origin.y + task.dirY * task.maxLen, fz + 28.0f },
                    false, raysUsed);
                if (sitSide.hit) {
                    CandidateSpot spot{};
                    if (TryValidateSit(cell, world, filter, fz, sitSide, cfg, raysUsed, spot)) {
                        MarkerManager::Get().SpawnMarker(cell, spot, cfg);
                    }
                }
            }

            // Rail lean probe at waist height (+48)
            bool placedRail = false;
            if (cfg.enableRailLean && (task.doneStages & kStageRail) == 0) {
                if (!hasRoomFor(1 + kRailChainRays)) {
                    probeQueue_.push_front(std::move(task));
                    break;
                }
                task.doneStages |= kStageRail;
                const RayHit railHit = RayCastSolid(
                    world, filter,
                    { task.origin.x, task.origin.y, fz + 48.0f },
                    { task.origin.x + task.dirX * task.maxLen, task.origin.y + task.dirY * task.maxLen, fz + 48.0f },
                    false, raysUsed);
                if (railHit.hit) {
                    CandidateSpot spot{};
                    if (TryValidateRailLean(cell, world, filter, fz, railHit, cfg, raysUsed, spot)) {
                        placedRail = MarkerManager::Get().SpawnMarker(cell, spot, cfg);
                    }
                }
            }

            // Wall lean probe at shoulder height (+72)
            if (cfg.enableWallLean && !placedRail && (task.doneStages & kStageWall) == 0) {
                if (!hasRoomFor(1 + kWallChainRays)) {
                    probeQueue_.push_front(std::move(task));
                    break;
                }
                task.doneStages |= kStageWall;
                const RayHit wallHit = RayCastSolid(
                    world, filter,
                    { task.origin.x, task.origin.y, fz + 72.0f },
                    { task.origin.x + task.dirX * task.maxLen, task.origin.y + task.dirY * task.maxLen, fz + 72.0f },
                    cfg.allowTreeLean, raysUsed);
                if (wallHit.hit) {
                    CandidateSpot spot{};
                    if (TryValidateWallLean(cell, world, filter, fz, wallHit, cfg, raysUsed, spot)) {
                        MarkerManager::Get().SpawnMarker(cell, spot, cfg);
                    }
                }
            }
        }

        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::scoped_lock lk(statsMutex_);
        lastScanMs_ = ms;
        pendingProbes_ = probeQueue_.size();
        scannedTileCount_ = tileState_.size();
    }

    std::vector<RejectedProbe> SurfaceScanner::GetRejectLogSnapshot() const
    {
        std::scoped_lock lk(statsMutex_);
        return { rejectLog_.begin(), rejectLog_.end() };
    }

    std::vector<std::pair<std::string, int>> SurfaceScanner::GetTopHazardObjects(std::size_t count) const
    {
        std::vector<std::pair<std::string, int>> out;
        {
            std::scoped_lock lk(statsMutex_);
            out.assign(hazardObjects_.begin(), hazardObjects_.end());
        }
        std::ranges::sort(out, [](const auto& a, const auto& b) { return a.second > b.second; });
        if (out.size() > count) {
            out.resize(count);
        }
        return out;
    }

    bool SurfaceScanner::IsQueueBusy() const
    {
        std::scoped_lock lk(statsMutex_);
        return pendingProbes_ > 0;
    }

    std::size_t SurfaceScanner::PendingProbeCount() const
    {
        std::scoped_lock lk(statsMutex_);
        return pendingProbes_;
    }

    std::vector<RejectedProbe> SurfaceScanner::GetRejectedSnapshot() const
    {
        std::scoped_lock lk(statsMutex_);
        return { rejected_.begin(), rejected_.end() };
    }

    ScanStats SurfaceScanner::GetStatsSnapshot() const
    {
        ScanStats out{};
        std::scoped_lock lk(statsMutex_);
        out.lastScanMs = lastScanMs_;
        out.pendingProbes = pendingProbes_;
        out.scannedTiles = scannedTileCount_;
        for (std::size_t i = 0; i < rejectArray_.size(); ++i) {
            if (rejectArray_[i] > 0) {
                out.rejectCounts.emplace(RejectReasonName(static_cast<RejectReason>(i)), rejectArray_[i]);
            }
        }
        return out;
    }
}
