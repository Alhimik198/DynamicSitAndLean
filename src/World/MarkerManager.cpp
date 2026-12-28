#include "PCH.h"
#include "Core/TextUtils.h"
#include "World/MarkerManager.h"

#include "World/WaterQuery.h"

#include "Core/MathUtils.h"
#include "World/NavMeshValidator.h"

namespace DynamicSitAndLean
{
    namespace
    {
        std::uint64_t NowMs() noexcept
        {
            return static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
        }

        // Something burning that a seat must keep its distance from. The old
        // hazard test only looked at the object a validating ray hit, so a brazier
        // standing beside a stone ledge was never measured at all.
        bool IsFireRef(RE::TESBoundObject* base, RE::FormType ft) noexcept
        {
            if (!base) {
                return false;
            }
            if (ft == RE::FormType::Hazard) {
                return true;
            }
            if (const char* edid = base->GetFormEditorID(); edid && *edid && IsFireHazardName(edid)) {
                return true;
            }
            if (const char* name = base->GetName(); name && *name && IsFireHazardName(name)) {
                return true;
            }
            if (const auto* model = skyrim_cast<RE::TESModel*>(base)) {
                if (const char* path = model->GetModel(); path && *path && IsFireHazardName(path)) {
                    return true;
                }
            }
            return false;
        }

        bool IsWaterRef(RE::TESBoundObject* base, RE::FormType ft) noexcept
        {
            if (!base) {
                return false;
            }
            if (ft == RE::FormType::Water) {
                return true;
            }
            if (ft != RE::FormType::Activator && ft != RE::FormType::Static &&
                ft != RE::FormType::MovableStatic) {
                return false;
            }
            // Water planes are recognised by their model, not their name: the
            // stream pieces in a city are unnamed statics.
            if (const auto* model = skyrim_cast<RE::TESModel*>(base)) {
                if (const char* path = model->GetModel(); path && *path && IsWaterName(path)) {
                    return true;
                }
            }
            if (const char* edid = base->GetFormEditorID(); edid && *edid) {
                return IsWaterName(edid);
            }
            return false;
        }

        bool IsMarkerBusy(const ActiveMarker& m, std::uint64_t nowMs) noexcept
        {
            return static_cast<bool>(m.occupiedBy) ||
                   (static_cast<bool>(m.reservedBy) && nowMs < m.reservedUntilMs);
        }

        const char* KindLabel(MarkerKind kind) noexcept
        {
            switch (kind) {
            case MarkerKind::kSit: return "SIT";
            case MarkerKind::kWallLean: return "WALL";
            case MarkerKind::kRailLean: return "RAIL";
            }
            return "?";
        }

        // Assign only when the text really changed: re-seating the same NPC then
        // costs one compare instead of a string write, and an equal-or-shorter name
        // reuses the existing buffer.
        void AssignOccupantName(ActiveMarker& m, const char* name)
        {
            // Brought into UTF-8 here, where it enters the plugin: the name goes on
            // to the telemetry JSON, and raw code-page bytes made that throw.
            const std::string nm = (name && *name) ? GameTextToUtf8(name) : std::string{ "NPC" };
            if (m.occupantName != nm) {
                m.occupantName = nm;
            }
        }

        void ReleaseActorFromFurniture(RE::Actor* actor)
        {
            if (!actor || actor->IsDeleted() || actor->IsDead()) {
                return;
            }
            if (auto* proc = actor->GetActorRuntimeData().currentProcess) {
                proc->ClearFurniture(actor);
            }
            actor->EvaluatePackage(true, false);
        }

        void MoveMarkerRef(RE::TESObjectREFR* ref, RE::TESObjectCELL* cell, const RE::NiPoint3& pos, float yawRad)
        {
            if (!ref || !cell || ref->IsDeleted()) {
                return;
            }
            using MoveToFn = void(
                RE::TESObjectREFR*,
                const RE::ObjectRefHandle&,
                RE::TESObjectCELL*,
                RE::TESWorldSpace*,
                const RE::NiPoint3&,
                const RE::NiPoint3&);
            static REL::Relocation<MoveToFn> moveTo{ RELOCATION_ID(56227, 56626) };
            const RE::ObjectRefHandle none{};
            auto* world = cell->IsInteriorCell() ? nullptr : cell->GetRuntimeData().worldSpace;
            const RE::NiPoint3 rotRad{ 0.0f, 0.0f, yawRad };
            moveTo(ref, none, cell, world, pos, rotRad);
            if (ref->Is3DLoaded()) {
                ref->Update3DPosition(true);
            }
        }

        RE::NiPoint3 ComputeMarkerSurfacePt(MarkerKind kind, const RE::NiPoint3& pos, const Math::Vec3& fwd) noexcept
        {
            return (kind == MarkerKind::kSit)
                ? RE::NiPoint3{ pos.x, pos.y, Math::SitSeatZFromMarkerZ(pos.z) }
                : RE::NiPoint3{ pos.x - fwd.x * 18.0f, pos.y - fwd.y * 18.0f, pos.z + 55.0f };
        }
    }

    bool MarkerManager::IsMarkerRefReady(const RE::TESObjectREFR* ref) noexcept
    {
        if (!ref || ref->IsDeleted() || ref->IsDisabled()) {
            return false;
        }
        auto* cell = ref->GetParentCell();
        return cell && cell->IsAttached();
    }

    RE::TESFurniture* MarkerManager::GetBaseFormForKind(MarkerKind kind) const noexcept
    {
        switch (kind) {
        case MarkerKind::kSit: return sitBase_;
        case MarkerKind::kWallLean: return wallBase_;
        case MarkerKind::kRailLean: return railBase_;
        }
        return nullptr;
    }

    MarkerManager& MarkerManager::Get()
    {
        static MarkerManager instance;
        return instance;
    }

    bool MarkerManager::ResolveBaseForms()
    {
        sitBase_ = RE::TESForm::LookupByID<RE::TESFurniture>(kSitBaseID);
        wallBase_ = RE::TESForm::LookupByID<RE::TESFurniture>(kWallBaseID);
        railBase_ = RE::TESForm::LookupByID<RE::TESFurniture>(kRailBaseID);
        logger::info(
            "[Markers] Resolved vanilla FURN bases: sit={} (0x{:08X}) wall={} (0x{:08X}) rail={} (0x{:08X})",
            sitBase_ != nullptr, kSitBaseID,
            wallBase_ != nullptr, kWallBaseID,
            railBase_ != nullptr, kRailBaseID);
        return sitBase_ && wallBase_ && railBase_;
    }

    bool MarkerManager::IsOurBaseForm(const RE::TESBoundObject* base) const noexcept
    {
        if (!base) {
            return false;
        }
        const auto id = base->GetFormID();
        return id == kSitBaseID || id == kWallBaseID || id == kRailBaseID;
    }

    void MarkerManager::EnsureCellCache(RE::TESObjectCELL* cell, SurfaceScanner* scanner)
    {
        if (!cell || !cell->IsAttached()) {
            return;
        }
        const RE::FormID cellID = cell->GetFormID();
        auto& cache = cellCaches_[cellID];
        const bool needRefs = !cache.refsScanned;
        const bool needAnchors = (scanner != nullptr) && !cache.anchorsQueued;
        if (!needRefs && !needAnchors) {
            return;
        }

        const auto cfg = Settings::Get().GetSnapshot();
        auto* player = RE::PlayerCharacter::GetSingleton();
        const RE::NiPoint3 playerPos = player ? player->GetPosition() : RE::NiPoint3{};
        const float maxRSq = cfg.scanRadius * cfg.scanRadius;
        int queuedAnchors = 0;

        if (needRefs) {
            cache.refsScannedMs = NowMs();
        }
        cell->ForEachReference([&](RE::TESObjectREFR* ref) {
            if (!ref || ref->IsDeleted() || ref->IsDisabled()) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            const RE::FormID rid = ref->GetFormID();
            if (IsOurMarker(rid)) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            auto* base = ref->GetBaseObject();
            if (!base) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            if (ref->IsDynamicForm() && IsOurBaseForm(base)) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            const auto ft = base->GetFormType();
            const RE::NiPoint3 pos = ref->GetPosition();

            if (needRefs) {
                AppendObstacle(ref, base, static_cast<std::uint8_t>(ft), cache);
            }
            if (needRefs && IsWaterRef(base, ft)) {
                CellCache::WaterVolume wv{};
                wv.centre = pos;
                const auto& bd = base->boundData;
                const float scale = std::clamp(ref->GetScale(), 0.1f, 10.0f);
                const float ex = static_cast<float>(bd.boundMax.x - bd.boundMin.x) * 0.5f * scale;
                const float ey = static_cast<float>(bd.boundMax.y - bd.boundMin.y) * 0.5f * scale;
                // Bounds ignore the reference's rotation, so take the larger of the
                // two extents for both axes: over-covering water is the safe error.
                const float ext = std::max({ ex, ey, 64.0f });
                // Only small water objects get a box. A live test found the brook
                // in Whiterun is one activator whose model holds the road as well,
                // so its bound spans the whole street: a box there would either
                // miss the water or forbid the street. Large water is handled by
                // WaterQuery, which reads the engine's own water surfaces.
                if (ext <= 400.0f) {
                    wv.halfX = ext;
                    wv.halfY = ext;
                    wv.topZ = pos.z;
                    cache.waters.push_back(wv);
                }
            } else if (needRefs && IsFireRef(base, ft)) {
                // Checked before the furniture branch: a brazier is an Activator
                // or Static, so it would otherwise fall through to the anchor
                // branch and never be recorded as something to stay away from.
                cache.fires.push_back(pos);
            } else if (needRefs && (ft == RE::FormType::Furniture || ft == RE::FormType::IdleMarker)) {
                cache.vanillaMarkers.push_back(pos);
            } else if (needRefs && ft == RE::FormType::Door) {
                cache.doors.push_back(pos);
            } else if (needAnchors && queuedAnchors < 32 &&
                       (ft == RE::FormType::Static || ft == RE::FormType::MovableStatic ||
                        ft == RE::FormType::Activator || ft == RE::FormType::Container)) {
                const float dx = pos.x - playerPos.x;
                const float dy = pos.y - playerPos.y;
                if ((dx * dx + dy * dy) <= maxRSq) {
                    const auto& bd = base->boundData;
                    const float h = static_cast<float>(bd.boundMax.z - bd.boundMin.z) * std::clamp(ref->GetScale(), 0.3f, 3.0f);
                    const char* edid = base->GetFormEditorID();
                    const char* name = base->GetName();
                    const bool banned = (edid && *edid && IsBlacklistedName(edid)) || (name && *name && IsBlacklistedName(name));
                    if (!banned && h >= cfg.minSitHeight * 0.8f && h <= cfg.maxRailHeight + 16.0f) {
                        scanner->EnqueueObjectAnchor(cell, pos, h);
                        ++queuedAnchors;
                    }
                }
            }
            return RE::BSContainer::ForEachResult::kContinue;
        });

        if (needRefs) {
            cache.refsScanned = true;
        }
        if (needAnchors) {
            cache.anchorsQueued = true;
        }
    }

    void MarkerManager::EnsureNearbyCellCaches(
        RE::TESObjectCELL* originCell,
        const RE::NiPoint3& pos,
        float radius,
        SurfaceScanner* scanner)
    {
        for (auto* c : GatherOverlappingAttachedCells(originCell, pos, radius)) {
            EnsureCellCache(c, scanner);
        }
    }

    void MarkerManager::InvalidateCellCache(RE::FormID cellID)
    {
        cellCaches_.erase(cellID);
    }

    void MarkerManager::InvalidateAllCellCaches()
    {
        cellCaches_.clear();
    }

    void MarkerManager::RebuildIndex()
    {
        idToIndex_.clear();
        idToIndex_.reserve(markers_.size());
        presetIdToIndex_.clear();
        cellAutoCounts_.clear();
        cellPresetCounts_.clear();
        autoMarkerCount_ = 0;
        for (std::size_t i = 0; i < markers_.size(); ++i) {
            const auto& m = markers_[i];
            idToIndex_[m.refID] = i;
            if (m.source == MarkerSource::kPreset) {
                ++cellPresetCounts_[m.cellID];
                if (!m.presetId.empty()) {
                    presetIdToIndex_[m.presetId] = i;
                }
            } else {
                ++cellAutoCounts_[m.cellID];
                ++autoMarkerCount_;
            }
        }
        ++generation_;
        PublishSnapshotCache();
    }

    void MarkerManager::PublishSnapshotCache()
    {
        std::scoped_lock lk(snapshotMutex_);
        snapshotCache_ = markers_;
    }

    int MarkerManager::CountAutoInCell(RE::FormID cellID) const noexcept
    {
        const auto it = cellAutoCounts_.find(cellID);
        return (it != cellAutoCounts_.end()) ? it->second : 0;
    }

    int MarkerManager::CountPresetInCell(RE::FormID cellID) const noexcept
    {
        const auto it = cellPresetCounts_.find(cellID);
        return (it != cellPresetCounts_.end()) ? it->second : 0;
    }

    bool MarkerManager::HasPresetMarkersInCell(RE::FormID cellID) const noexcept
    {
        return CountPresetInCell(cellID) > 0;
    }

    bool MarkerManager::CanAcceptMoreMarkers(RE::TESObjectCELL* cell, const SettingsData& cfg) const
    {
        if (!cell) {
            return false;
        }
        const RE::FormID cellID = cell->GetFormID();
        const int cellCount = CountAutoInCell(cellID);
        return autoMarkerCount_ < cfg.maxActiveMarkers && cellCount < cfg.maxMarkersPerCell;
    }

    bool MarkerManager::CanAcceptOrEvict(RE::TESObjectCELL* cell, const RE::NiPoint3& playerPos, const SettingsData& cfg) const
    {
        if (!cell) {
            return false;
        }
        const RE::FormID cellID = cell->GetFormID();
        const int cellCount = CountAutoInCell(cellID);
        const bool needCellRoom = (cellCount >= cfg.maxMarkersPerCell);
        const bool needGlobalRoom = (autoMarkerCount_ >= cfg.maxActiveMarkers);
        if (!needCellRoom && !needGlobalRoom) {
            return true;
        }

        const auto now = NowMs();
        const float minEvictDistSq = (cfg.scanRadius * 0.75f) * (cfg.scanRadius * 0.75f);
        for (const auto& m : markers_) {
            if (m.source == MarkerSource::kPreset) {
                continue;
            }
            if (needCellRoom && m.cellID != cellID) {
                continue;
            }
            if (IsMarkerBusy(m, now)) {
                continue;
            }
            if (Math::Dist2DSq(Math::ToVec3(m.pos), Math::ToVec3(playerPos)) > minEvictDistSq) {
                return true;
            }
        }
        return false;
    }

    bool MarkerManager::TryMakeRoomForSpot(
        RE::TESObjectCELL* targetCell,
        const RE::NiPoint3& playerPos,
        const RE::NiPoint3& spotPos,
        const SettingsData& cfg)
    {
        if (!targetCell) {
            return false;
        }
        const RE::FormID cellID = targetCell->GetFormID();
        const int cellCount = CountAutoInCell(cellID);
        const bool needCellRoom = (cellCount >= cfg.maxMarkersPerCell);
        const bool needGlobalRoom = (autoMarkerCount_ >= cfg.maxActiveMarkers);
        if (!needCellRoom && !needGlobalRoom) {
            return true;
        }

        const auto now = NowMs();
        const float spotDist = Math::Dist2D(Math::ToVec3(playerPos), Math::ToVec3(spotPos));
        const float minEvictDist = std::max(spotDist + 256.0f, cfg.scanRadius * 0.75f);
        float bestDist = minEvictDist;
        auto victim = markers_.end();

        for (auto it = markers_.begin(); it != markers_.end(); ++it) {
            if (it->source == MarkerSource::kPreset) {
                continue;
            }
            if (needCellRoom && it->cellID != cellID) {
                continue;
            }
            if (IsMarkerBusy(*it, now)) {
                continue;
            }
            const float d = Math::Dist2D(Math::ToVec3(it->pos), Math::ToVec3(playerPos));
            if (d > bestDist) {
                bestDist = d;
                victim = it;
            }
        }
        if (victim == markers_.end()) {
            return false;
        }

        SurfaceScanner::Get().InvalidateTileAt(victim->spaceID, victim->pos);
        DestroyRef(victim->refID, false, victim->handle);
        markers_.erase(victim);
        RebuildIndex();
        return CanAcceptMoreMarkers(targetCell, cfg);
    }

    MarkerManager::SpotKey MarkerManager::MakeSpotKey(RE::FormID spaceID, const RE::NiPoint3& pos) noexcept
    {
        return SpotKey{
            spaceID,
            Math::GridIndex(pos.x, kSpotGridSize),
            Math::GridIndex(pos.y, kSpotGridSize)
        };
    }

    void MarkerManager::EnsureSpatialIndex() const
    {
        if (spatialGen_ == generation_) {
            return;
        }
        // Empty the buckets but keep them: a rebuild then reuses their storage
        // instead of allocating a vector per occupied cell every time.
        for (auto& [key, bucket] : spatialIndex_) {
            bucket.clear();
        }
        for (std::size_t i = 0; i < markers_.size(); ++i) {
            const auto& m = markers_[i];
            const SpotKey posKey = MakeSpotKey(m.spaceID, m.pos);
            spatialIndex_[posKey].push_back(i);
            // Both tests in IsSpotAllowed measure from a different point, so a marker
            // is reachable from either of its two cells.
            const SpotKey surfKey = MakeSpotKey(m.spaceID, m.surfacePt);
            if (!(surfKey == posKey)) {
                spatialIndex_[surfKey].push_back(i);
            }
        }
        spatialGen_ = generation_;
    }

    namespace
    {
        bool HasAnyCollision(RE::NiAVObject* obj, int depth = 0) noexcept
        {
            if (!obj || depth > 6) {
                return false;
            }
            if (obj->GetCollisionObject() != nullptr) {
                return true;
            }
            if (auto* node = obj->AsNode()) {
                for (auto& child : node->GetChildren()) {
                    if (child && HasAnyCollision(child.get(), depth + 1)) {
                        return true;
                    }
                }
            }
            return false;
        }

        bool IsFireRefText(RE::TESObjectREFR* ref, RE::TESBoundObject* base) noexcept
        {
            if (ref) {
                if (const char* onm = ref->GetDisplayFullName(); onm && *onm && IsFireHazardName(onm)) {
                    return true;
                }
            }
            if (base) {
                if (const char* eid = base->GetFormEditorID(); eid && *eid && IsFireHazardName(eid)) {
                    return true;
                }
                if (const auto* mod = skyrim_cast<RE::TESModel*>(base)) {
                    if (const char* mp = mod->GetModel(); mp && *mp && IsFireHazardName(mp)) {
                        return true;
                    }
                }
            }
            return false;
        }
    }

    bool MarkerManager::AppendObstacle(
        RE::TESObjectREFR* ref, RE::TESBoundObject* base, std::uint8_t formType, CellCache& cache)
    {
        if (!ref || !base) {
            return false;
        }
        const auto& bd = base->boundData;
        const float sc = std::clamp(ref->GetScale(), 0.05f, 10.0f);
        const float extX = static_cast<float>(bd.boundMax.x - bd.boundMin.x) * sc;
        const float extY = static_cast<float>(bd.boundMax.y - bd.boundMin.y) * sc;
        const float extZ = static_cast<float>(bd.boundMax.z - bd.boundMin.z) * sc;
        // STAT (34) is normally the building itself, so it is not on the list. A mod
        // can place small props as statics, though, and in Solitude a dozen shields
        // and weapons around a crate were invisible to this test. Small ones count;
        // the size rule keeps walls, floors and trims out, and the floor cut-off in
        // the clearance test keeps flagstones out.
        const bool smallStatic = (formType == 34) && IsSmallStatic(extX, extY, extZ);
        // Small flora (TREE 38) inside planters and beds: keep seats out of bushes
        // and flowers without treating full-sized trees as clutter.
        const bool smallFlora = (formType == 38) && IsSmallFloraObstacle(extX, extY, extZ);
        if (!IsBodyBlockingFormType(formType) && !smallStatic && !smallFlora) {
            return false;
        }
        // A light source with no body: Lux fills interiors with these, and they were
        // blocking wall leans from a metre above the floor. A light is an obstacle
        // only when it is a lamp you could knock over, which means loaded 3D with a
        // collision object. Same for MSTT ambient dust beams (FXAmbBeamDust01.nif)
        // and non-colliding small static drapes (unless it is a fire).
        if (formType == 31 || ((formType == 36 || smallStatic) && !IsFireRefText(ref, base))) {
            auto* node = ref->Get3D();
            if (!node || !HasAnyCollision(node)) {
                return false;
            }
        }
        const float hx = extX * 0.5f;
        const float hy = extY * 0.5f;
        const float hz = extZ * 0.5f;
        // A box this large is a building, a rock face or a room-sized activator.
        // Those belong to the hazard and navmesh tests; treating one as an object on
        // a surface would empty whole rooms.
        if (hx <= 0.0f || hy <= 0.0f ||
            hx > Clearance::kMaxObjectExtent || hy > Clearance::kMaxObjectExtent) {
            return false;
        }
        CellCache::Obstacle ob{};
        ob.centre = ref->GetPosition();
        ob.halfX = hx;
        ob.halfY = hy;
        // A plate is flat; give everything a little body so a zero-height bound
        // cannot slip between the floor cut-off and a zone.
        ob.halfZ = std::max(hz, 2.0f);
        ob.yaw = ref->GetAngleZ();
        ob.refID = ref->GetFormID();
        if (const char* onm = ref->GetDisplayFullName(); onm && *onm) {
            ob.name = GameTextToUtf8(onm);
        } else if (const char* eid = base->GetFormEditorID(); eid && *eid) {
            ob.name = eid;
        } else {
            ob.name = std::format("0x{:08X}", ob.refID);
        }
        ob.smallStatic = smallStatic;
        cache.obstacles.push_back(std::move(ob));
        return true;
    }

    int MarkerManager::GetSmallStaticObstacleCount() const noexcept
    {
        // Counted on demand: the caches are cleared a cell at a time, so a running
        // total would only ever grow.
        int n = 0;
        for (const auto& [cellID, cache] : cellCaches_) {
            for (const auto& ob : cache.obstacles) {
                if (ob.smallStatic) {
                    ++n;
                }
            }
            (void)cellID;
        }
        return n;
    }

    void MarkerManager::RefreshObstacles(RE::TESObjectCELL* cell, CellCache& cache)
    {
        if (!cell || !cell->IsAttached()) {
            return;
        }
        cache.obstacles.clear();
        cache.refsScannedMs = NowMs();
        cell->ForEachReference([&](RE::TESObjectREFR* ref) {
            if (!ref || ref->IsDeleted() || ref->IsDisabled()) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            const RE::FormID rid = ref->GetFormID();
            if (IsOurMarker(rid)) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            auto* base = ref->GetBaseObject();
            if (!base) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            if (ref->IsDynamicForm() && IsOurBaseForm(base)) {
                return RE::BSContainer::ForEachResult::kContinue;
            }
            AppendObstacle(ref, base, static_cast<std::uint8_t>(base->GetFormType()), cache);
            return RE::BSContainer::ForEachResult::kContinue;
        });
    }

    bool MarkerManager::IsSpotClear(
        RE::TESObjectCELL* cell,
        const RE::NiPoint3& markerPos,
        float yaw,
        float topZ,
        MarkerKind kind,
        RE::FormID supportRefID,
        Blocker* outBlocker)
    {
        if (!cell) {
            return true;
        }
        const auto volumes = (kind == MarkerKind::kSit)        ? Clearance::VolumesForSit(topZ)
                           : (kind == MarkerKind::kRailLean)   ? Clearance::VolumesForRailLean(topZ)
                                                               : Clearance::VolumesForWallLean();
        if (volumes.empty()) {
            return true;
        }

        // Objects can sit in a neighbouring cell: a tavern counter runs along the
        // seam, and the vase on it belongs to whichever cell its own origin is in.
        const RE::FormID ownCell = cell->GetFormID();
        for (const auto& [cellID, cache] : cellCaches_) {
            if (!cache.refsScanned) {
                continue;
            }
            for (const auto& ob : cache.obstacles) {
                if (ob.refID == supportRefID) {
                    continue;  // the thing the pose rests on is not in its way
                }
                // Cheap reject before the box arithmetic.
                if (std::fabs(ob.centre.x - markerPos.x) > 200.0f ||
                    std::fabs(ob.centre.y - markerPos.y) > 200.0f ||
                    std::fabs(ob.centre.z - markerPos.z) > 220.0f) {
                    continue;
                }
                Clearance::Obstacle local{};
                Clearance::ToMarkerFrame(
                    markerPos.x, markerPos.y, markerPos.z, yaw,
                    ob.centre.x, ob.centre.y, ob.centre.z,
                    ob.halfX, ob.halfY, ob.halfZ, ob.yaw, local);
                for (const auto& v : volumes) {
                    if (!Clearance::Overlaps(v, local)) {
                        continue;
                    }
                    // Verify the cached blocker is still enabled and present right now,
                    // so disabling or removing an object frees the marker immediately.
                    if (auto* live = RE::TESForm::LookupByID<RE::TESObjectREFR>(ob.refID);
                        !live || live->IsDeleted() || live->IsDisabled()) {
                        continue;
                    }
                    if (outBlocker) {
                        outBlocker->refID = ob.refID;
                        outBlocker->name = ob.name;
                        outBlocker->zone = Clearance::ZoneName(v.zone);
                    }
                    return false;
                }
            }
            (void)cellID;
        }
        (void)ownCell;
        return true;
    }

    bool MarkerManager::IsSpotAllowed(
        RE::TESObjectCELL* cell,
        const RE::NiPoint3& markerPos,
        const RE::NiPoint3& surfacePt,
        MarkerKind kind,
        float yaw,
        RE::FormID supportRefID,
        const SettingsData& cfg,
        const char*& outReason,
        std::string* outDetail)
    {
        if (!cell) {
            outReason = "no_cell";
            return false;
        }

        // Is anything standing where the body, the hands or the seat would be? This
        // runs for every kind, not just seats: the tavern had a vase exactly where a
        // leaning man's chest goes and a sack in front of another wall lean.
        {
            Blocker blocker{};
            if (!IsSpotClear(cell, markerPos, yaw, surfacePt.z - markerPos.z, kind,
                             supportRefID, &blocker)) {
                outReason = "cluttered";
                if (outDetail) {
                    *outDetail = std::format("{} in the way of the {} (0x{:08X})",
                        blocker.name, blocker.zone, blocker.refID);
                }
                return false;
            }
        }

        const float spacingSq = cfg.minMarkerSpacing * cfg.minMarkerSpacing;
        const float surfSpacing = cfg.minMarkerSpacing * 0.75f;
        const float surfSpacingSq = surfSpacing * surfSpacing;
        const RE::FormID spaceID = SpaceIdOfCell(cell);

        // Same two tests as before, run only on markers the grid says could be in
        // range. Note the markers considered are now those of this coordinate space
        // only: previously a marker left over in another worldspace or interior
        // could block a spot that merely shared its x/y numerically.
        const auto tooClose = [&](std::size_t i) noexcept {
            const auto& m = markers_[i];
            if (Math::Dist2DSq(Math::ToVec3(m.pos), Math::ToVec3(markerPos)) < spacingSq &&
                std::fabs(m.pos.z - markerPos.z) < 72.0f) {
                return true;
            }
            return Math::Dist2DSq(Math::ToVec3(m.surfacePt), Math::ToVec3(surfacePt)) < surfSpacingSq &&
                   std::fabs(m.surfacePt.z - surfacePt.z) < 60.0f;
        };

        EnsureSpatialIndex();
        const int ring = Math::GridRingFor(
            std::max(cfg.minMarkerSpacing, surfSpacing), kSpotGridSize);
        const SpotKey posCentre = MakeSpotKey(spaceID, markerPos);
        const SpotKey surfCentre = MakeSpotKey(spaceID, surfacePt);
        const int sweeps = (posCentre == surfCentre) ? 1 : 2;
        for (int sweep = 0; sweep < sweeps; ++sweep) {
            const SpotKey centre = (sweep == 0) ? posCentre : surfCentre;
            for (std::int32_t dy = -ring; dy <= ring; ++dy) {
                for (std::int32_t dx = -ring; dx <= ring; ++dx) {
                    const auto it = spatialIndex_.find(
                        SpotKey{ centre.spaceID, centre.gx + dx, centre.gy + dy });
                    if (it == spatialIndex_.end()) {
                        continue;
                    }
                    for (const std::size_t idx : it->second) {
                        if (tooClose(idx)) {
                            outReason = "spacing";
                            return false;
                        }
                    }
                }
            }
        }

        // The engine's own water surfaces, which belong to no particular cell: a
        // river segment registered in a neighbouring cell still covers this point,
        // and the surface carries its slope, so a sloping river reads correctly.
        {
            WaterQuery::Hit hit{};
            if (WaterQuery::Get().IsUnderWater(markerPos.x, markerPos.y, markerPos.z, 24.0f, &hit)) {
                // Spelled out so a false reject can be read without guessing which
                // surface did it: a live test needed exactly this.
                outReason = "water";
                if (outDetail) {
                    *outDetail = std::format(
                        "surface #{} '{}' waterZ={:.0f} floorZ={:.0f} depth={:.0f} box z {:.0f}..{:.0f}",
                        hit.index, hit.name, hit.waterZ, hit.floorZ, hit.waterZ - hit.floorZ,
                        hit.boxMinZ, hit.boxMaxZ);
                }
                return false;
            }
        }

        // 320 is a floor, not a filter radius: water volumes are rectangles tested
        // separately, and a stream piece in a neighbouring cell still has to be in
        // the gathered set for that test to see it.
        const float queryRadius = std::max({ cfg.minVanillaMarkerDist, cfg.minDoorDist, cfg.minFireDist, 320.0f });
        if (queryRadius > 0.0f) {
            const float vanSq = cfg.minVanillaMarkerDist * cfg.minVanillaMarkerDist;
            const float doorSq = cfg.minDoorDist * cfg.minDoorDist;
            const auto cells = GatherOverlappingAttachedCells(cell, markerPos, queryRadius);
            for (auto* c : cells) {
                EnsureCellCache(c, nullptr);
                const auto cit = cellCaches_.find(c->GetFormID());
                if (cit == cellCaches_.end()) {
                    continue;
                }
                if (cfg.minVanillaMarkerDist > 0.0f) {
                    for (const auto& vp : cit->second.vanillaMarkers) {
                        if (Math::Dist2DSq(Math::ToVec3(vp), Math::ToVec3(markerPos)) < vanSq &&
                            std::fabs(vp.z - markerPos.z) < 90.0f) {
                            outReason = "vanilla";
                            return false;
                        }
                    }
                }
                // Water first: standing in a stream is worse than standing near a
                // door, and the check is a footprint test, not a radius.
                for (const auto& wv : cit->second.waters) {
                    // Same depth rule as WaterQuery: ankle-deep is not a reason to
                    // refuse a seat, and water hundreds of units up is a storey.
                    const float depth = wv.topZ - markerPos.z;
                    if (depth <= 24.0f || depth > 300.0f) {
                        continue;
                    }
                    if (std::fabs(markerPos.x - wv.centre.x) <= wv.halfX &&
                        std::fabs(markerPos.y - wv.centre.y) <= wv.halfY) {
                        outReason = "water";
                        if (outDetail) {
                            *outDetail = std::format(
                                "small water object at [{:.0f},{:.0f},{:.0f}] depth={:.0f}",
                                wv.centre.x, wv.centre.y, wv.topZ, depth);
                        }
                        return false;
                    }
                }
                if (cfg.minFireDist > 0.0f) {
                    const float fireSq = cfg.minFireDist * cfg.minFireDist;
                    for (const auto& fp : cit->second.fires) {
                        // Generous vertically: a brazier bowl sits well above the
                        // floor the seat is measured from.
                        if (Math::Dist2DSq(Math::ToVec3(fp), Math::ToVec3(markerPos)) < fireSq &&
                            std::fabs(fp.z - markerPos.z) < 160.0f) {
                            outReason = "fire";
                            return false;
                        }
                    }
                }
                if (cfg.minDoorDist > 0.0f) {
                    for (const auto& dp : cit->second.doors) {
                        if (Math::Dist2DSq(Math::ToVec3(dp), Math::ToVec3(markerPos)) < doorSq &&
                            std::fabs(dp.z - markerPos.z) < 110.0f) {
                            outReason = "door";
                            return false;
                        }
                    }
                }
            }
        }

        (void)kind;
        outReason = nullptr;
        return true;
    }

    bool MarkerManager::SpawnMarker(RE::TESObjectCELL* cell, const CandidateSpot& spot, const SettingsData& cfg)
    {
        if (!cell || !cell->IsAttached()) {
            return false;
        }
        RE::TESFurniture* base = nullptr;
        switch (spot.kind) {
        case MarkerKind::kSit: base = sitBase_; break;
        case MarkerKind::kWallLean: base = wallBase_; break;
        case MarkerKind::kRailLean: base = railBase_; break;
        }
        if (!base) {
            return false;
        }

        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!dh) {
            return false;
        }

        if (!cell->IsInteriorCell()) {
            if (auto* tes = RE::TES::GetSingleton()) {
                if (auto* exactCell = tes->GetCell(spot.markerPos); exactCell && exactCell->IsAttached()) {
                    cell = exactCell;
                }
            }
        }
        auto* player = RE::PlayerCharacter::GetSingleton();
        const RE::NiPoint3 playerPos = player ? player->GetPosition() : spot.markerPos;
        if (!TryMakeRoomForSpot(cell, playerPos, spot.markerPos, cfg)) {
            return false;
        }

        auto* world = cell->IsInteriorCell() ? nullptr : cell->GetRuntimeData().worldSpace;
        const RE::NiPoint3 rotRad{ 0.0f, 0.0f, spot.yaw };
        const auto handle = dh->CreateReferenceAtLocation(
            base, spot.markerPos, rotRad, cell, world, nullptr, nullptr, {}, false, true);
        auto ref = handle.get();
        if (!ref) {
            return false;
        }

        ActiveMarker m{};
        m.refID = ref->GetFormID();
        m.handle = handle;
        m.cellID = cell->GetFormID();
        m.spaceID = SpaceIdOfCell(cell);
        m.kind = spot.kind;
        m.source = MarkerSource::kAuto;
        m.pos = spot.markerPos;
        m.surfacePt = spot.surfacePt;
        m.normal = spot.normal;
        m.yaw = spot.yaw;
        m.surfaceHeight = spot.surfaceHeight;
        m.floorZ = spot.floorZ;
        m.hitRefID = spot.hitRefID;
        m.hitBaseID = spot.hitBaseID;
        m.hitFormType = spot.hitFormType;
        m.hitName = spot.hitName;
        m.hitModel = spot.hitModel;
        m.navFlags = spot.navFlags;
        m.createdMs = NowMs();
        m.lastUsedMs = m.createdMs;
        idToIndex_[m.refID] = markers_.size();
        ++cellAutoCounts_[m.cellID];
        ++autoMarkerCount_;
        markers_.push_back(std::move(m));
        ++generation_;
        PublishSnapshotCache();

        if (cfg.debugLog) {
            if (!loggedFirstSpawn3D_) {
                loggedFirstSpawn3D_ = true;
                logger::info(
                    "[Markers] Spawned kind={} ref=0x{:08X} pos=({:.1f},{:.1f},{:.1f}) yawDeg={:.1f} has3D={}",
                    static_cast<int>(spot.kind), ref->GetFormID(),
                    spot.markerPos.x, spot.markerPos.y, spot.markerPos.z,
                    spot.yaw * Math::kRadToDeg, ref->Is3DLoaded());
            } else {
                logger::info(
                    "[Markers] Spawned kind={} ref=0x{:08X} pos=({:.1f},{:.1f},{:.1f}) yawDeg={:.1f}",
                    static_cast<int>(spot.kind), ref->GetFormID(),
                    spot.markerPos.x, spot.markerPos.y, spot.markerPos.z,
                    spot.yaw * Math::kRadToDeg);
            }
        }
        return true;
    }

    void MarkerManager::DestroyRef(RE::FormID refID, bool releaseOccupant, RE::ObjectRefHandle handle)
    {
        RE::NiPointer<RE::TESObjectREFR> refPtr = handle ? handle.get() : RE::NiPointer<RE::TESObjectREFR>{};
        RE::TESObjectREFR* ref = refPtr ? refPtr.get() : (refID ? RE::TESForm::LookupByID<RE::TESObjectREFR>(refID) : nullptr);
        if (!ref || ref->IsDeleted()) {
            return;
        }
        if (releaseOccupant) {
            if (auto* used = ref->extraList.GetByType<RE::ExtraUsedMarkers>()) {
                for (const auto& entry : used->usedMarkers) {
                    if (auto actorPtr = entry.actorinMarker.get()) {
                        ReleaseActorFromFurniture(actorPtr.get());
                    }
                }
            }
        }
        if (ref->IsDynamicForm() && IsOurBaseForm(ref->GetBaseObject())) {
            if (!ref->IsDisabled()) {
                ref->Disable();
            }
            ref->SetDelete(true);
        }
    }

    void MarkerManager::RefreshOccupancy(const SettingsData& cfg)
    {
        const auto now = NowMs();
        prevOccupantIds_.clear();
        prevOccupantIds_.reserve(markers_.size());
        bool changed = false;

        for (auto& m : markers_) {
            RE::FormID prevId = 0;
            if (auto prevPtr = m.occupiedBy.get()) {
                prevId = prevPtr->GetFormID();
            }
            prevOccupantIds_.push_back(prevId);
            m.occupiedBy.reset();
            // occupantName is left alone here and cleared below only if the marker
            // really ended up free, so an unchanged occupant costs no string write.
            if (m.reservedBy && now >= m.reservedUntilMs) {
                m.reservedBy.reset();
                m.reservedNpcID = 0;
                m.reservedUntilMs = 0;
                m.reservedName.clear();
                changed = true;
            }
        }

        if (auto* pl = RE::ProcessLists::GetSingleton()) {
            for (auto& h : pl->highActorHandles) {
                auto actorPtr = h.get();
                auto* actor = actorPtr.get();
                if (!actor || actor->IsDeleted() || actor->IsDead()) {
                    continue;
                }
                const auto furnH = actor->GetOccupiedFurniture();
                auto furnPtr = furnH.get();
                if (!furnPtr) {
                    continue;
                }
                const auto it = idToIndex_.find(furnPtr->GetFormID());
                if (it == idToIndex_.end()) {
                    continue;
                }
                auto& m = markers_[it->second];
                m.occupiedBy = actor->GetHandle();
                AssignOccupantName(m, actor->GetDisplayFullName());
                m.lastUsedMs = now;
                if (m.reservedNpcID == actor->GetFormID()) {
                    m.reservedBy.reset();
                    m.reservedNpcID = 0;
                    m.reservedUntilMs = 0;
                    m.reservedName.clear();
                }
            }
        }

        // Also inspect ExtraUsedMarkers for actors approaching a reserved marker.
        for (auto& m : markers_) {
            if (m.occupiedBy) {
                continue;
            }
            auto refPtr = m.handle.get();
            if (!refPtr) {
                continue;
            }
            if (auto* used = refPtr->extraList.GetByType<RE::ExtraUsedMarkers>()) {
                for (const auto& entry : used->usedMarkers) {
                    if (auto actorPtr = entry.actorinMarker.get()) {
                        m.occupiedBy = actorPtr->GetHandle();
                        AssignOccupantName(m, actorPtr->GetDisplayFullName());
                        m.lastUsedMs = now;
                        break;
                    }
                }
            }
        }

        for (std::size_t i = 0; i < markers_.size(); ++i) {
            RE::FormID newId = 0;
            if (auto curPtr = markers_[i].occupiedBy.get()) {
                newId = curPtr->GetFormID();
            } else {
                markers_[i].occupantName.clear();  // keeps capacity, never allocates
            }
            if (newId != prevOccupantIds_[i]) {
                changed = true;
                if (cfg.debugLog && newId != 0) {
                    logger::info(
                        "[Markers] Marker 0x{:08X} ({}) occupied by '{}' (0x{:08X})",
                        markers_[i].refID, KindLabel(markers_[i].kind),
                        markers_[i].occupantName, newId);
                }
            }
        }
        if (changed) {
            ++generation_;
            PublishSnapshotCache();
        }
    }

    void MarkerManager::EvictFarOrOld(const RE::NiPoint3& playerPos, const SettingsData& cfg)
    {
        const auto now = NowMs();
        const float despawnSq = cfg.despawnRadius * cfg.despawnRadius;
        const std::size_t beforeCount = markers_.size();

        std::erase_if(markers_, [&](const ActiveMarker& m) {
            if (m.source == MarkerSource::kPreset) {
                return false;
            }
            if (IsMarkerBusy(m, now)) {
                return false;
            }
            auto ref = m.handle.get();
            if (!ref || ref->IsDeleted()) {
                SurfaceScanner::Get().InvalidateTileAt(m.spaceID, m.pos);
                return true;
            }
            if (Math::Dist2DSq(Math::ToVec3(m.pos), Math::ToVec3(playerPos)) > despawnSq) {
                SurfaceScanner::Get().InvalidateTileAt(m.spaceID, m.pos);
                DestroyRef(m.refID, false, m.handle);
                return true;
            }
            return false;
        });

        while (autoMarkerCount_ > cfg.maxActiveMarkers) {
            auto victim = markers_.end();
            float bestDistSq = -1.0f;
            for (auto it = markers_.begin(); it != markers_.end(); ++it) {
                if (it->source == MarkerSource::kPreset || IsMarkerBusy(*it, now)) {
                    continue;
                }
                const float d2 = Math::Dist2DSq(Math::ToVec3(it->pos), Math::ToVec3(playerPos));
                if (d2 > bestDistSq) {
                    bestDistSq = d2;
                    victim = it;
                }
            }
            if (victim == markers_.end()) {
                break;  // all remaining auto markers are actively occupied/reserved
            }
            SurfaceScanner::Get().InvalidateTileAt(victim->spaceID, victim->pos);
            DestroyRef(victim->refID, false, victim->handle);
            markers_.erase(victim);
            --autoMarkerCount_;
        }

        if (markers_.size() != beforeCount) {
            RebuildIndex();
        }
    }

    void MarkerManager::Tick(float dtSec, const SettingsData& cfg)
    {
        maintenanceTimer_ -= dtSec;
        if (maintenanceTimer_ > 0.0f) {
            return;
        }
        maintenanceTimer_ = 0.75f;

        RefreshOccupancy(cfg);
        if (auto* player = RE::PlayerCharacter::GetSingleton()) {
            const auto playerPos = player->GetPosition();
            EvictFarOrOld(playerPos, cfg);
            RecheckClearanceNearPlayer(playerPos, cfg);
        }
    }

    void MarkerManager::RecheckClearanceNearPlayer(const RE::NiPoint3& playerPos, const SettingsData& cfg)
    {
        // Objects get picked up, dropped and moved. The cache was built once when
        // the cell loaded, so a marker blocked by a crate stayed blocked after the
        // crate was gone, and a seat stayed free after a tankard was put on it.
        const auto now = NowMs();
        constexpr std::uint64_t kObstacleCacheMs = 4000;
        constexpr float         kNearPlayer = 1200.0f;
        constexpr int           kPerTick = 4;

        // Only the objects are re-read, not the whole cache: clearing refsScanned
        // would make EnsureCellCache append the doors, fires and water a second time
        // on top of the ones already there, and it only runs while the scanner does.
        for (auto& [cellID, cache] : cellCaches_) {
            if (cache.refsScanned && now - cache.refsScannedMs > kObstacleCacheMs) {
                if (auto* c = RE::TESForm::LookupByID<RE::TESObjectCELL>(cellID)) {
                    RefreshObstacles(c, cache);
                }
            }
        }

        int  done = 0;
        bool changed = false;
        for (auto& m : markers_) {
            // A marker that has never been looked at goes first and does not count
            // against the budget: after a cell loads, its presets would otherwise pass
            // as free for the first few seconds.
            const bool firstLook = (m.nextClearCheckMs == 0);
            if (!firstLook && done >= kPerTick) {
                break;
            }
            if (now < m.nextClearCheckMs) {
                continue;
            }
            // Somebody is using it: leave them be. Standing up is their business.
            if (m.occupiedBy || m.reservedBy) {
                continue;
            }
            if (!firstLook &&
                Math::Dist2DSq(Math::ToVec3(m.pos), Math::ToVec3(playerPos)) > kNearPlayer * kNearPlayer) {
                continue;
            }
            auto ref = ResolveMarkerRef(m.refID);
            if (!ref) {
                continue;
            }
            auto* cell = ref->GetParentCell();
            if (!cell) {
                continue;
            }
            m.nextClearCheckMs = now + 3000 + static_cast<std::uint64_t>((m.refID % 7) * 300);
            if (!firstLook) {
                ++done;
            }

            // Measure the surface the pose actually rests on, rather than trust the
            // stored one. A preset saved in the tavern recorded it 55 above the floor
            // while rays find the counter at 74, so the hands zone - only 30 units
            // tall - was being tested under the counter top.
            float topZ = m.surfacePt.z - m.pos.z;
            RE::FormID supportID = m.hitRefID;
            bool  surfaceKnown = false;
            float surfaceZ = m.surfacePt.z;
            if (m.kind != MarkerKind::kWallLean) {
                if (auto* world = cell->GetbhkWorld()) {
                    auto* player = RE::PlayerCharacter::GetSingleton();
                    const std::uint32_t filter = SurfaceScanner::ResolveCollisionFilter(player);
                    // Look where the marker says its surface is. Probing a fixed
                    // distance out fitted one tavern preset, whose surface is 18 units
                    // out, and missed every automatic railing, which records 36: the
                    // ray then found the floor and called the railing wrong.
                    const auto pts = Clearance::SurfaceProbePoints(
                        m.pos.x, m.pos.y, m.yaw, m.surfacePt.x, m.surfacePt.y);
                    // What counts as the surface at all. Below this it is the floor,
                    // above it something else entirely.
                    const float lowZ = m.pos.z + ((m.kind == MarkerKind::kRailLean) ? 20.0f : 2.0f);
                    const float highZ = m.pos.z + 100.0f;
                    float bestZ = 0.0f;
                    RE::TESObjectREFR* bestRef = nullptr;
                    for (const auto& pt : pts) {
                        const RE::NiPoint3 from{ pt.x, pt.y, m.pos.z + 140.0f };
                        const RE::NiPoint3 to{ pt.x, pt.y, m.pos.z - 8.0f };
                        const auto top = SurfaceScanner::CastSolidRay(world, filter, from, to, false);
                        if (!top.hit || top.point.z < lowZ || top.point.z > highZ) {
                            continue;
                        }
                        // The highest plausible surface: a railing's own top, not the
                        // step beside it.
                        if (!surfaceKnown || top.point.z > bestZ) {
                            bestZ = top.point.z;
                            bestRef = top.ref;
                            surfaceKnown = true;
                        }
                    }
                    if (surfaceKnown) {
                        surfaceZ = bestZ;
                        topZ = bestZ - m.pos.z;
                        // The thing it rests on is not in its way. A preset records no
                        // support of its own, which is how the chest under a seat came
                        // back as an object blocking the feet of the pose on it.
                        if (bestRef && supportID == 0) {
                            supportID = bestRef->GetFormID();
                        }
                    }
                    // No sample found a surface: say nothing. The scanner validated
                    // this spot with its own rays, and a silence here is not evidence
                    // against it.
                }
            }

            // Does the pose agree with the surface that is really there? Decided by
            // what the pose allows, not by the configured limit: in the tavern the
            // counter is at 74 and fMaxRailHeight is 74 as well.
            const char* poseFault = nullptr;
            if (surfaceKnown && m.kind != MarkerKind::kWallLean) {
                const float drift = surfaceZ - m.surfacePt.z;
                if (std::fabs(drift) > 10.0f) {
                    const float newTop = topZ;
                    const bool reachable = (m.kind == MarkerKind::kRailLean)
                        ? (newTop >= 30.0f && newTop <= 78.0f)   // hands rest on it
                        : (newTop >= cfg.minSitHeight && newTop <= cfg.maxSitHeight);
                    if (reachable) {
                        // Move the pose onto the surface instead of switching it off.
                        m.surfacePt.z = surfaceZ;
                        m.surfaceHeight = surfaceZ - m.floorZ;
                        if (cfg.debugLog) {
                            logger::info("[Markers] 0x{:08X} surface corrected by {:.0f} to {:.0f}",
                                m.refID, drift, surfaceZ);
                        }
                        ++generation_;
                        changed = true;
                    } else {
                        poseFault = "surface";
                    }
                }
            }

            Blocker blocker{};
            bool clear = IsSpotClear(cell, m.pos, m.yaw, topZ, m.kind, supportID, &blocker);
            if (poseFault) {
                clear = false;
                blocker.refID = supportID;
                blocker.name = std::format("surface at {:.0f}, pose expects {:.0f}",
                    surfaceZ, m.surfacePt.z);
                blocker.zone = poseFault;
            }
            if (clear == !m.blocked) {
                continue;  // nothing changed
            }
            m.blocked = !clear;
            m.blockedByRefID = clear ? 0 : blocker.refID;
            m.blockedByName = clear ? std::string{} : blocker.name;
            m.blockedZone = clear ? std::string{} : blocker.zone;
            // Switched off, never deleted: a preset keeps its place and its file, and
            // a marker the person put there by hand stays where they put it.
            ref->Disable();
            if (clear) {
                ref->Enable(false);
            }
            if (cfg.debugLog) {
                if (clear) {
                    logger::info("[Markers] 0x{:08X} is free again", m.refID);
                } else {
                    logger::info("[Markers] 0x{:08X} blocked: {} in the way of the {} (0x{:08X})",
                        m.refID, blocker.name, blocker.zone, blocker.refID);
                }
            }
            ++generation_;
            changed = true;
        }
        // Publish when something actually changed, not merely when markers were
        // looked at: a first look can correct a height without blocking anything.
        if (changed) {
            PublishSnapshotCache();
        }
        (void)done;
    }

    void MarkerManager::ClearAutoMarkers(bool releaseOccupants)
    {
        const std::size_t beforeCount = markers_.size();
        std::erase_if(markers_, [&](const ActiveMarker& m) {
            if (m.source != MarkerSource::kAuto) {
                return false;
            }
            DestroyRef(m.refID, releaseOccupants, m.handle);
            return true;
        });
        cellCaches_.clear();
        if (markers_.size() != beforeCount) {
            RebuildIndex();
            logger::info("[Markers] Cleared {} auto markers (releaseOccupants={})", beforeCount - markers_.size(), releaseOccupants);
        }
    }

    bool MarkerManager::DetachAutoMarker(RE::FormID refID)
    {
        const auto it = idToIndex_.find(refID);
        if (it == idToIndex_.end()) {
            return false;
        }
        const std::size_t idx = it->second;
        if (markers_[idx].source != MarkerSource::kAuto) {
            return false;
        }
        markers_.erase(markers_.begin() + static_cast<std::ptrdiff_t>(idx));
        RebuildIndex();
        PublishSnapshotCache();
        return true;
    }

    void MarkerManager::ClearAutoMarkersInCell(RE::FormID cellID, bool releaseOccupants)
    {
        const std::size_t beforeCount = markers_.size();
        std::erase_if(markers_, [&](const ActiveMarker& m) {
            if (m.source != MarkerSource::kAuto || m.cellID != cellID) {
                return false;
            }
            DestroyRef(m.refID, releaseOccupants, m.handle);
            return true;
        });
        if (markers_.size() != beforeCount) {
            RebuildIndex();
        }
    }

    void MarkerManager::ClearPresetMarkers(bool releaseOccupants)
    {
        const std::size_t beforeCount = markers_.size();
        std::erase_if(markers_, [&](const ActiveMarker& m) {
            if (m.source != MarkerSource::kPreset) {
                return false;
            }
            DestroyRef(m.refID, releaseOccupants, m.handle);
            return true;
        });
        if (markers_.size() != beforeCount) {
            RebuildIndex();
            logger::info("[Markers] Cleared {} preset markers (releaseOccupants={})", beforeCount - markers_.size(), releaseOccupants);
        }
    }

    void MarkerManager::ClearAll(bool releaseOccupants)
    {
        ClearAutoMarkers(releaseOccupants);
        ClearPresetMarkers(releaseOccupants);
        cellCaches_.clear();
        logger::info("[Markers] Cleared all dynamic markers (releaseOccupants={})", releaseOccupants);
    }

    void MarkerManager::OnCellDetached(RE::FormID cellID)
    {
        InvalidateCellCache(cellID);
        const auto now = NowMs();
        const std::size_t beforeCount = markers_.size();
        std::erase_if(markers_, [&](const ActiveMarker& m) {
            if (m.cellID != cellID) {
                return false;
            }
            if (m.source == MarkerSource::kPreset) {
                // Keep preset reference alive in the cell; PresetStore::SyncCell will re-adopt it.
                return true;
            }
            if (IsMarkerBusy(m, now)) {
                return false;
            }
            DestroyRef(m.refID, false, m.handle);
            return true;
        });
        if (markers_.size() != beforeCount) {
            RebuildIndex();
        }
    }

    void MarkerManager::OnSave(SKSE::SerializationInterface* intfc)
    {
        if (!intfc) {
            return;
        }
        std::vector<std::uint32_t> autoIds;
        autoIds.reserve(static_cast<std::size_t>(std::max(autoMarkerCount_, 0)));
        for (const auto& m : markers_) {
            if (m.source == MarkerSource::kAuto) {
                autoIds.push_back(m.refID);
            }
        }
        const std::uint32_t count = static_cast<std::uint32_t>(autoIds.size());
        if (!intfc->OpenRecord(kRecordType, kRecordVersion) || !intfc->WriteRecordData(count)) {
            logger::error("[Markers] Failed to write co-save header");
            return;
        }
        for (const std::uint32_t id : autoIds) {
            if (!intfc->WriteRecordData(id)) {
                logger::error("[Markers] Failed to write marker FormID 0x{:08X}", id);
                break;
            }
        }
    }

    void MarkerManager::OnLoad(SKSE::SerializationInterface* intfc, std::uint32_t version, std::uint32_t)
    {
        pendingLoadIds_.clear();
        if (version != kRecordVersion) {
            return;
        }
        std::uint32_t count = 0;
        if (!intfc->ReadRecordData(count)) {
            return;
        }
        pendingLoadIds_.reserve(std::min<std::uint32_t>(count, 4096));
        for (std::uint32_t i = 0; i < count && i < 4096; ++i) {
            std::uint32_t rawId = 0;
            if (!intfc->ReadRecordData(rawId)) {
                break;
            }
            RE::FormID resolved = 0;
            if (rawId != 0 && intfc->ResolveFormID(rawId, resolved) && resolved != 0) {
                pendingLoadIds_.push_back(resolved);
            }
        }
    }

    void MarkerManager::OnRevert()
    {
        markers_.clear();
        idToIndex_.clear();
        presetIdToIndex_.clear();
        cellAutoCounts_.clear();
        cellPresetCounts_.clear();
        autoMarkerCount_ = 0;
        cellCaches_.clear();
        pendingLoadIds_.clear();
        prevOccupantIds_.clear();
        // Hard-release the grid here (the per-rebuild path only empties buckets),
        // so a session's worth of visited cells does not keep its keys forever.
        spatialIndex_.clear();
        loggedFirstSpawn3D_ = false;
        ++generation_;
        PublishSnapshotCache();
    }

    void MarkerManager::OnPostLoadGame()
    {
        if (pendingLoadIds_.empty()) {
            return;
        }
        int adopted = 0;
        int cleaned = 0;

        // Gather actors currently sitting on furniture so we don't delete an in-use marker.
        std::unordered_set<RE::FormID> inUseFurns;
        if (auto* pl = RE::ProcessLists::GetSingleton()) {
            for (auto& h : pl->highActorHandles) {
                if (auto a = h.get()) {
                    if (auto f = a->GetOccupiedFurniture().get()) {
                        inUseFurns.insert(f->GetFormID());
                    }
                }
            }
        }

        for (const RE::FormID id : pendingLoadIds_) {
            auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
            if (!ref || ref->IsDeleted() || !ref->IsDynamicForm() || !IsOurBaseForm(ref->GetBaseObject())) {
                continue;
            }
            auto* cell = ref->GetParentCell();
            bool hasApproaching = false;
            if (auto* used = ref->extraList.GetByType<RE::ExtraUsedMarkers>()) {
                for (const auto& entry : used->usedMarkers) {
                    if (entry.actorinMarker.get()) {
                        hasApproaching = true;
                        break;
                    }
                }
            }
            if (cell && cell->IsAttached() && (inUseFurns.contains(id) || hasApproaching)) {
                ActiveMarker m{};
                m.refID = id;
                m.handle = ref->GetHandle();
                m.cellID = cell->GetFormID();
                m.spaceID = SpaceIdOfCell(cell);
                const auto bid = ref->GetBaseObject()->GetFormID();
                m.kind = (bid == kWallBaseID) ? MarkerKind::kWallLean :
                         (bid == kRailBaseID) ? MarkerKind::kRailLean : MarkerKind::kSit;
                m.pos = ref->GetPosition();
                m.yaw = ref->GetAngle().z;
                const Math::Vec3 fwd = Math::ForwardFromYaw(m.yaw);
                m.normal = Math::ToNi(fwd);
                m.floorZ = m.pos.z;
                m.surfacePt = (m.kind == MarkerKind::kSit)
                    ? RE::NiPoint3{ m.pos.x, m.pos.y, Math::SitSeatZFromMarkerZ(m.pos.z) }
                    : RE::NiPoint3{ m.pos.x - fwd.x * 18.0f, m.pos.y - fwd.y * 18.0f, m.pos.z + 55.0f };
                m.createdMs = NowMs();
                m.lastUsedMs = m.createdMs;
                markers_.push_back(std::move(m));
                ++adopted;
            } else {
                if (!ref->IsDisabled()) {
                    ref->Disable();
                }
                ref->SetDelete(true);
                ++cleaned;
            }
        }
        pendingLoadIds_.clear();
        RebuildIndex();
        logger::info("[Markers] Post-load co-save sync: adopted={} cleaned={}", adopted, cleaned);
    }

    std::vector<ActiveMarker> MarkerManager::FindFreeMarkersInReach(
        RE::FormID spaceID,
        const RE::NiPoint3& npcPos,
        float maxDist,
        float maxDz,
        std::size_t maxResults) const
    {
        std::vector<ActiveMarker> result;
        if (maxResults == 0) {
            return result;
        }
        const auto now = NowMs();
        const float maxDistSq = maxDist * maxDist;
        std::vector<std::pair<float, std::size_t>> scored;
        scored.reserve(16);
        for (std::size_t i = 0; i < markers_.size(); ++i) {
            const auto& m = markers_[i];
            if (spaceID != 0 && m.spaceID != spaceID) {
                continue;
            }
            if (IsMarkerBusy(m, now)) {
                continue;
            }
            if (std::fabs(m.floorZ - npcPos.z) > maxDz) {
                continue;
            }
            const float d2 = Math::Dist2DSq(Math::ToVec3(m.pos), Math::ToVec3(npcPos));
            if (d2 > maxDistSq) {
                continue;
            }
            auto ref = m.handle.get();
            if (!IsMarkerRefReady(ref.get())) {
                continue;
            }
            scored.emplace_back(d2, i);
        }
        std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        const std::size_t n = std::min(scored.size(), maxResults);
        result.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            result.push_back(markers_[scored[i].second]);
        }
        return result;
    }

    RE::NiPointer<RE::TESObjectREFR> MarkerManager::ResolveMarkerRef(RE::FormID refID) const
    {
        const auto it = idToIndex_.find(refID);
        if (it == idToIndex_.end()) {
            return {};
        }
        return markers_[it->second].handle.get();
    }

    bool MarkerManager::ReserveMarker(
        RE::FormID refID,
        RE::ObjectRefHandle npc,
        RE::FormID npcFormID,
        std::string_view npcName,
        std::uint64_t durationMs)
    {
        const auto it = idToIndex_.find(refID);
        if (it == idToIndex_.end()) {
            return false;
        }
        const auto now = NowMs();
        auto& m = markers_[it->second];
        if (m.occupiedBy || (m.reservedBy && now < m.reservedUntilMs && m.reservedNpcID != npcFormID)) {
            return false;
        }
        m.reservedBy = npc;
        m.reservedNpcID = npcFormID;
        m.reservedUntilMs = now + durationMs;
        m.reservedName = npcName;
        m.lastUsedMs = now;
        ++generation_;
        PublishSnapshotCache();
        return true;
    }

    void MarkerManager::ReleaseReservation(RE::FormID refID, RE::FormID npcFormID)
    {
        const auto it = idToIndex_.find(refID);
        if (it == idToIndex_.end()) {
            return;
        }
        auto& m = markers_[it->second];
        if (npcFormID != 0 && m.reservedNpcID != npcFormID) {
            return;
        }
        if (m.reservedBy || m.reservedNpcID != 0) {
            m.reservedBy.reset();
            m.reservedNpcID = 0;
            m.reservedUntilMs = 0;
            m.reservedName.clear();
            ++generation_;
            PublishSnapshotCache();
        }
    }

    void MarkerManager::MarkUsed(RE::FormID refID)
    {
        const auto it = idToIndex_.find(refID);
        if (it != idToIndex_.end()) {
            markers_[it->second].lastUsedMs = NowMs();
        }
    }

    bool MarkerManager::IsOurMarker(RE::FormID refID) const
    {
        return idToIndex_.contains(refID);
    }

    RE::FormID MarkerManager::SpawnOrAdoptPresetMarker(
        RE::TESObjectCELL* cell,
        const std::string& presetId,
        MarkerKind kind,
        const RE::NiPoint3& pos,
        float yawRad,
        float floorZ,
        RE::FormID existingRefID)
    {
        if (!cell || !cell->IsAttached() || presetId.empty()) {
            return 0;
        }
        if (const auto pit = presetIdToIndex_.find(presetId); pit != presetIdToIndex_.end()) {
            return UpdatePresetMarkerPose(presetId, cell, kind, pos, yawRad, floorZ);
        }

        RE::TESFurniture* base = GetBaseFormForKind(kind);
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (!base || !dh) {
            return 0;
        }

        RE::ObjectRefHandle handle{};
        RE::NiPointer<RE::TESObjectREFR> refPtr{};
        if (existingRefID != 0) {
            if (auto* existing = RE::TESForm::LookupByID<RE::TESObjectREFR>(existingRefID);
                existing && !existing->IsDeleted() && existing->IsDynamicForm() &&
                existing->GetBaseObject() && existing->GetBaseObject()->GetFormID() == base->GetFormID()) {
                handle = existing->GetHandle();
                refPtr = handle.get();
                if (refPtr) {
                    if (refPtr->IsDisabled()) {
                        refPtr->Enable(false);
                    }
                    const auto curPos = refPtr->GetPosition();
                    const float dYaw = std::fabs(std::remainder(refPtr->GetAngle().z - yawRad, 2.0f * std::numbers::pi_v<float>));
                    if (refPtr->GetParentCell() != cell || curPos.GetDistance(pos) > 0.25f || dYaw > 0.002f) {
                        MoveMarkerRef(refPtr.get(), cell, pos, yawRad);
                    }
                }
            }
        }

        if (!refPtr) {
            auto* world = cell->IsInteriorCell() ? nullptr : cell->GetRuntimeData().worldSpace;
            const RE::NiPoint3 rotRad{ 0.0f, 0.0f, yawRad };
            handle = dh->CreateReferenceAtLocation(base, pos, rotRad, cell, world, nullptr, nullptr, {}, false, true);
            refPtr = handle.get();
            if (!refPtr) {
                return 0;
            }
        }

        const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
        ActiveMarker m{};
        m.refID = refPtr->GetFormID();
        m.handle = handle;
        m.cellID = cell->GetFormID();
        m.spaceID = SpaceIdOfCell(cell);
        m.kind = kind;
        m.source = MarkerSource::kPreset;
        m.presetId = presetId;
        m.pos = pos;
        m.normal = Math::ToNi(fwd);
        m.yaw = yawRad;
        m.floorZ = floorZ;
        m.surfacePt = ComputeMarkerSurfacePt(kind, pos, fwd);
        m.createdMs = NowMs();
        m.lastUsedMs = m.createdMs;

        const std::size_t idx = markers_.size();
        markers_.push_back(std::move(m));
        idToIndex_[markers_[idx].refID] = idx;
        presetIdToIndex_[presetId] = idx;
        ++cellPresetCounts_[markers_[idx].cellID];
        ++generation_;
        PublishSnapshotCache();
        return markers_[idx].refID;
    }

    RE::FormID MarkerManager::UpdatePresetMarkerPose(
        const std::string& presetId,
        RE::TESObjectCELL* cell,
        MarkerKind kind,
        const RE::NiPoint3& pos,
        float yawRad,
        float floorZ)
    {
        const auto pit = presetIdToIndex_.find(presetId);
        if (pit == presetIdToIndex_.end()) {
            return SpawnOrAdoptPresetMarker(cell, presetId, kind, pos, yawRad, floorZ, 0);
        }

        auto& m = markers_[pit->second];
        auto* targetCell = (cell && cell->IsAttached()) ? cell : RE::TESForm::LookupByID<RE::TESObjectCELL>(m.cellID);
        if (!targetCell || !targetCell->IsAttached()) {
            return m.refID;
        }

        if (m.kind != kind) {
            DestroyRef(m.refID, true, m.handle);
            markers_.erase(markers_.begin() + static_cast<std::ptrdiff_t>(pit->second));
            RebuildIndex();
            return SpawnOrAdoptPresetMarker(targetCell, presetId, kind, pos, yawRad, floorZ, 0);
        }

        auto refPtr = m.handle.get();
        if (!refPtr || refPtr->IsDeleted()) {
            markers_.erase(markers_.begin() + static_cast<std::ptrdiff_t>(pit->second));
            RebuildIndex();
            return SpawnOrAdoptPresetMarker(targetCell, presetId, kind, pos, yawRad, floorZ, 0);
        }

        if (refPtr->IsDisabled()) {
            refPtr->Enable(false);
        }
        MoveMarkerRef(refPtr.get(), targetCell, pos, yawRad);

        const bool movedCell = (m.cellID != targetCell->GetFormID());
        if (movedCell) {
            --cellPresetCounts_[m.cellID];
            m.cellID = targetCell->GetFormID();
            m.spaceID = SpaceIdOfCell(targetCell);
            ++cellPresetCounts_[m.cellID];
        }
        const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
        m.pos = pos;
        m.yaw = yawRad;
        m.floorZ = floorZ;
        m.normal = Math::ToNi(fwd);
        m.surfacePt = ComputeMarkerSurfacePt(kind, pos, fwd);
        m.lastUsedMs = NowMs();
        ++generation_;
        PublishSnapshotCache();
        return m.refID;
    }

    void MarkerManager::RemovePresetMarker(const std::string& presetId, bool releaseOccupant)
    {
        const auto pit = presetIdToIndex_.find(presetId);
        if (pit == presetIdToIndex_.end()) {
            return;
        }
        const auto& m = markers_[pit->second];
        DestroyRef(m.refID, releaseOccupant, m.handle);
        markers_.erase(markers_.begin() + static_cast<std::ptrdiff_t>(pit->second));
        RebuildIndex();
    }

    std::optional<ActiveMarker> MarkerManager::FindMarkerByPresetId(const std::string& presetId) const
    {
        const auto pit = presetIdToIndex_.find(presetId);
        if (pit == presetIdToIndex_.end()) {
            return std::nullopt;
        }
        return markers_[pit->second];
    }

    std::optional<ActiveMarker> MarkerManager::FindMarkerByRefId(RE::FormID refID) const
    {
        const auto it = idToIndex_.find(refID);
        if (it == idToIndex_.end()) {
            return std::nullopt;
        }
        return markers_[it->second];
    }

    std::vector<ActiveMarker> MarkerManager::GetAutoMarkersInCell(RE::FormID cellID) const
    {
        std::vector<ActiveMarker> out;
        for (const auto& m : markers_) {
            if (m.source == MarkerSource::kAuto && m.cellID == cellID) {
                out.push_back(m);
            }
        }
        return out;
    }

    std::vector<ActiveMarker> MarkerManager::GetSnapshot() const
    {
        std::scoped_lock lk(snapshotMutex_);
        return snapshotCache_;
    }
}
