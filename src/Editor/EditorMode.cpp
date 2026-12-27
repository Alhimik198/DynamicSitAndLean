#include "PCH.h"
#include "Editor/EditorMode.h"

#include "Editor/BodyPose.h"

#include "AI/IdleDirector.h"
#include "Core/MathUtils.h"
#include "Physics/SurfaceScanner.h"
#include "World/MarkerManager.h"
#include "World/NavMeshValidator.h"
#include "World/PresetStore.h"

namespace DynamicSitAndLean::Editor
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

        float WrapDeg(float deg) noexcept
        {
            deg = std::fmod(deg, 360.0f);
            return (deg < 0.0f) ? (deg + 360.0f) : deg;
        }

        float SnapVal(float v, float step) noexcept
        {
            if (step <= 1e-4f) return v;
            return std::round(v / step) * step;
        }

        const char* KindLabel(MarkerKind k) noexcept
        {
            switch (k) {
            case MarkerKind::kSit: return "SIT";
            case MarkerKind::kWallLean: return "WALL";
            case MarkerKind::kRailLean: return "RAIL";
            }
            return "SIT";
        }

        bool InvertMatrix4x4(const float in[4][4], double out[4][4]) noexcept
        {
            double aug[4][8]{};
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    aug[r][c] = static_cast<double>(in[r][c]);
                    aug[r][c + 4] = (r == c) ? 1.0 : 0.0;
                }
            }
            for (int col = 0; col < 4; ++col) {
                int pivotRow = col;
                double maxAbs = std::fabs(aug[col][col]);
                for (int r = col + 1; r < 4; ++r) {
                    const double v = std::fabs(aug[r][col]);
                    if (v > maxAbs) {
                        maxAbs = v;
                        pivotRow = r;
                    }
                }
                if (maxAbs < 1e-12) {
                    return false;
                }
                if (pivotRow != col) {
                    for (int k = 0; k < 8; ++k) {
                        std::swap(aug[col][k], aug[pivotRow][k]);
                    }
                }
                const double invPivot = 1.0 / aug[col][col];
                for (int k = 0; k < 8; ++k) {
                    aug[col][k] *= invPivot;
                }
                for (int r = 0; r < 4; ++r) {
                    if (r == col) continue;
                    const double f = aug[r][col];
                    if (f == 0.0) continue;
                    for (int k = 0; k < 8; ++k) {
                        aug[r][k] -= f * aug[col][k];
                    }
                }
            }
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    out[r][c] = aug[r][c + 4];
                }
            }
            return true;
        }

        bool UnprojectClipPoint(const double inv[4][4], double ndcX, double ndcY, double ndcZ, RE::NiPoint3& out) noexcept
        {
            const double v[4] = { ndcX, ndcY, ndcZ, 1.0 };
            double res[4]{};
            for (int r = 0; r < 4; ++r) {
                res[r] = inv[r][0] * v[0] + inv[r][1] * v[1] + inv[r][2] * v[2] + inv[r][3] * v[3];
            }
            if (std::fabs(res[3]) < 1e-12) {
                return false;
            }
            out.x = static_cast<float>(res[0] / res[3]);
            out.y = static_cast<float>(res[1] / res[3]);
            out.z = static_cast<float>(res[2] / res[3]);
            return true;
        }

        RE::NiPoint3 QuaternionToAngles(const RE::NiQuaternion& q) noexcept
        {
            RE::NiPoint3 euler{};
            const double sinr = 2.0 * (q.w * q.x + q.y * q.z);
            const double cosr = 1.0 - 2.0 * (q.x * q.x + q.y * q.y);
            euler.x = static_cast<float>(-std::atan2(sinr, cosr));
            const double sinp = 2.0 * (q.w * q.y - q.z * q.x);
            euler.y = static_cast<float>(std::fabs(sinp) >= 1.0 ? std::copysign(Math::kPi * 0.5, sinp) : std::asin(sinp));
            const double siny = 2.0 * (q.w * q.z + q.x * q.y);
            const double cosy = 1.0 - 2.0 * (q.y * q.y + q.z * q.z);
            euler.z = static_cast<float>(-std::atan2(siny, cosy));
            return euler;
        }

        RE::NiPoint3 AnglesToForward(const RE::NiPoint3& ang) noexcept
        {
            const float cx = std::cos(ang.x);
            return { cx * std::sin(ang.z), cx * std::cos(ang.z), -std::sin(ang.x) };
        }

        RE::TESObjectCELL* ResolveTargetCell(RE::TESObjectCELL* fallbackCell, const RE::NiPoint3& pos)
        {
            if (!fallbackCell) return nullptr;
            if (!fallbackCell->IsInteriorCell()) {
                if (auto* tes = RE::TES::GetSingleton()) {
                    if (auto* exact = tes->GetCell(pos); exact && exact->IsAttached()) {
                        return exact;
                    }
                }
            }
            return fallbackCell;
        }

        struct HoverHit
        {
            std::string  presetId;             // empty for an auto-generated marker
            RE::FormID   refID{ 0 };
            RE::NiPoint3 pos{};                // needed to resolve the owning exterior cell
            bool         isAuto{ false };
            bool         found{ false };
        };

        // Picks the nearest marker on screen regardless of its source. Auto markers
        // used to be skipped entirely, so clicking one did nothing and said nothing -
        // the reported "cannot select a marker by clicking it".
        // Distance from the cursor to a screen-space segment, so the whole body
        // of the silhouette is clickable instead of one projected point.
        float DistToSegmentSq(float px, float py, float ax, float ay, float bx, float by) noexcept
        {
            const float dx = bx - ax;
            const float dy = by - ay;
            const float lenSq = dx * dx + dy * dy;
            float t = 0.0f;
            if (lenSq > 0.0001f) {
                t = std::clamp(((px - ax) * dx + (py - ay) * dy) / lenSq, 0.0f, 1.0f);
            }
            const float cx = ax + dx * t;
            const float cy = ay + dy * t;
            return (px - cx) * (px - cx) + (py - cy) * (py - cy);
        }

        HoverHit FindHoveredMarker(float mx, float my, float vw, float vh)
        {
            auto* cam = RE::Main::WorldRootCamera();
            if (!cam || vw <= 1.0f || vh <= 1.0f) {
                return {};
            }

            const auto toScreen = [&](const RE::NiPoint3& pt, float& ox, float& oy) {
                float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                if (!RE::NiCamera::WorldPtToScreenPt3(
                        cam->GetRuntimeData().worldToCam,
                        cam->GetRuntimeData2().port,
                        pt, sx, sy, sz, 1e-5f) ||
                    sz <= 0.0f || sz > 1.0f) {
                    return false;
                }
                ox = sx * vw;
                oy = (1.0f - sy) * vh;
                return true;
            };

            const auto markers = MarkerManager::Get().GetSnapshot();
            HoverHit best;
            // Pixels of slack around the body outline. Generous on purpose: the old
            // 40 px around a single point still made markers fiddly to grab.
            float bestDistSq = 26.0f * 26.0f;
            for (const auto& m : markers) {
                const float seatH = (m.kind == MarkerKind::kSit)
                    ? Math::SitSeatZFromMarkerZ(m.pos.z) - m.floorZ
                    : 0.0f;
                const Editor::BodyPose pose = Editor::MakeBodyPose(m.kind, seatH);
                const Math::Vec3 fwd = Math::ForwardFromYaw(m.yaw);
                const RE::NiPoint3 floorPt{ m.pos.x, m.pos.y, m.floorZ };

                // Head down to the feet: the spine of the silhouette.
                const RE::NiPoint3 headPt{
                    floorPt.x + fwd.x * pose.head.f,
                    floorPt.y + fwd.y * pose.head.f,
                    floorPt.z + pose.head.z
                };
                float hx = 0.0f, hy = 0.0f, fx = 0.0f, fy = 0.0f;
                if (!toScreen(headPt, hx, hy) || !toScreen(floorPt, fx, fy)) {
                    continue;
                }
                const float d2 = DistToSegmentSq(mx, my, hx, hy, fx, fy);
                if (d2 < bestDistSq) {
                    bestDistSq = d2;
                    const bool isPreset = (m.source == MarkerSource::kPreset) && !m.presetId.empty();
                    best.presetId = isPreset ? m.presetId : std::string{};
                    best.refID = m.refID;
                    best.pos = m.pos;
                    best.isAuto = !isPreset;
                    best.found = true;
                }
            }
            return best;
        }

        void QueueTask(std::function<void()> fn)
        {
            if (auto* tasks = SKSE::GetTaskInterface()) {
                tasks->AddTask([fn = std::move(fn)]() {
                    try {
                        fn();
                    } catch (const std::exception& e) {
                        logger::error("[EditorMode] Task exception: {}", e.what());
                    } catch (...) {
                        logger::error("[EditorMode] Unknown task exception");
                    }
                });
            }
        }
    }

    EditorMode& EditorMode::Get()
    {
        static EditorMode instance;
        return instance;
    }

    bool EditorMode::ScreenPointToWorldRay(
        float mouseX,
        float mouseY,
        float viewW,
        float viewH,
        RE::NiPoint3& outOrigin,
        RE::NiPoint3& outDir)
    {
        if (viewW <= 1.0f || viewH <= 1.0f) {
            return false;
        }
        auto* cam = RE::Main::WorldRootCamera();
        if (!cam) {
            return false;
        }
        double inv[4][4]{};
        if (!InvertMatrix4x4(cam->GetRuntimeData().worldToCam, inv)) {
            return false;
        }
        const double ndcX = 2.0 * (static_cast<double>(mouseX) / static_cast<double>(viewW)) - 1.0;
        const double ndcY = 1.0 - 2.0 * (static_cast<double>(mouseY) / static_cast<double>(viewH));

        RE::NiPoint3 p0{}, p1{};
        if (!UnprojectClipPoint(inv, ndcX, ndcY, 0.2, p0) ||
            !UnprojectClipPoint(inv, ndcX, ndcY, 0.8, p1)) {
            return false;
        }
        RE::NiPoint3 dir = p1 - p0;
        const float len = dir.Length();
        if (len < 1e-5f) {
            return false;
        }
        dir /= len;

        if (const auto* pc = RE::PlayerCamera::GetSingleton(); pc && pc->currentState) {
            RE::NiQuaternion q{};
            pc->currentState->GetRotation(q);
            const RE::NiPoint3 fwd = AnglesToForward(QuaternionToAngles(q));
            if (dir.Dot(fwd) < 0.0f) {
                dir = -dir;
            }
        } else {
            float sx = 0.0f, sy = 0.0f, sz = 0.0f;
            if (!RE::NiCamera::WorldPtToScreenPt3(
                    cam->GetRuntimeData().worldToCam,
                    cam->GetRuntimeData2().port,
                    cam->world.translate + dir * 200.0f,
                    sx, sy, sz, 1e-5f)) {
                dir = -dir;
            }
        }

        outOrigin = cam->world.translate;
        outDir = dir;
        return true;
    }

    void EditorMode::Reset()
    {
        tickPending_.store(false, std::memory_order_release);
        std::scoped_lock lk(mutex_);
        params_.pinned = false;
        params_.nudgeOffset = {};
        params_.lift = 0.0f;
        snap_.hasPose = false;
        snap_.hoveredPresetId.clear();
        snap_.hoveredMarkerID = 0;
        snap_.hoveredIsAuto = false;
        snap_.selectedPresetId.clear();
        snap_.locationEntries.clear();
    }

    void EditorMode::SyncFromSettings(const SettingsData& cfg)
    {
        std::scoped_lock lk(mutex_);
        params_.reach = cfg.editorReach;
        params_.autoAlign = cfg.editorAutoAlign;
        params_.snap = cfg.editorSnap;
    }

    EditorParams EditorMode::GetParams() const
    {
        std::scoped_lock lk(mutex_);
        return params_;
    }

    EditorSnapshot EditorMode::GetSnapshot() const
    {
        std::scoped_lock lk(mutex_);
        return snap_;
    }

    EditorToast EditorMode::GetToast() const
    {
        std::scoped_lock lk(toastMutex_);
        if (NowMs() >= toast_.expiresMs) {
            return {};
        }
        return toast_;
    }

    void EditorMode::Notify(std::string text, std::uint64_t durationMs)
    {
        std::scoped_lock lk(toastMutex_);
        toast_.text = std::move(text);
        toast_.expiresMs = NowMs() + durationMs;
    }

    void EditorMode::SetTool(EditorTool tool)
    {
        std::scoped_lock lk(mutex_);
        params_.tool = tool;
        if (tool != EditorTool::kPlace) {
            params_.pinned = false;
        }
        snap_.params = params_;
    }

    void EditorMode::SetKind(MarkerKind kind)
    {
        std::scoped_lock lk(mutex_);
        params_.activeKind = kind;
        snap_.params = params_;
    }

    void EditorMode::SetAutoAlign(bool on)
    {
        std::scoped_lock lk(mutex_);
        params_.autoAlign = on;
        snap_.params = params_;
    }

    void EditorMode::SetSnap(bool on)
    {
        std::scoped_lock lk(mutex_);
        params_.snap = on;
        snap_.params = params_;
    }

    void EditorMode::SetReach(float reach)
    {
        std::scoped_lock lk(mutex_);
        params_.reach = std::clamp(reach, 200.0f, 4000.0f);
        snap_.params = params_;
    }

    void EditorMode::AdjustWheel(float delta, bool shift, bool alt, bool ctrl, const SettingsData& cfg)
    {
        if (delta == 0.0f) return;
        const float dir = (delta > 0.0f) ? 1.0f : -1.0f;
        std::scoped_lock lk(mutex_);
        if (shift) {
            const float step = ctrl ? 1.0f : cfg.editorRotStepDeg;
            params_.yawOffsetDeg = WrapDeg(params_.yawOffsetDeg + dir * step);
        } else if (alt || params_.pinned) {
            const float step = ctrl ? 1.0f : (params_.snap ? cfg.editorGridStep : 6.0f);
            params_.lift += dir * step;
        } else {
            params_.reach = std::clamp(params_.reach + dir * 100.0f, 200.0f, 4000.0f);
        }
        snap_.params = params_;
    }

    void EditorMode::SetPinned(bool pin)
    {
        std::scoped_lock lk(mutex_);
        if (pin && !params_.pinned) {
            if (!snap_.hasPose) return;
            params_.anchorPos = snap_.pos;
            params_.anchorSurfacePt = snap_.surfacePt;
            params_.anchorNormal = snap_.normal;
            params_.anchorFloorZ = snap_.floorZ;
            params_.anchorYawRad = snap_.yawRad;
            params_.anchorOnSurface = snap_.onSurface;
            params_.nudgeOffset = {};
            params_.lift = 0.0f;
        } else if (!pin) {
            params_.nudgeOffset = {};
            params_.lift = 0.0f;
        }
        params_.pinned = pin;
        snap_.params = params_;
    }

    void EditorMode::ResetPose()
    {
        std::scoped_lock lk(mutex_);
        params_.yawOffsetDeg = 0.0f;
        params_.lift = 0.0f;
        params_.nudgeOffset = {};
        snap_.params = params_;
    }

    void EditorMode::SelectPreset(const std::string& id)
    {
        std::scoped_lock lk(mutex_);
        snap_.selectedPresetId = id;
    }

    void EditorMode::RefreshLocationSnapshotLocked(RE::TESObjectCELL* cell)
    {
        if (!cell) {
            snap_.locationName.clear();
            snap_.locationKey.clear();
            snap_.locationEntries.clear();
            snap_.presetCountHere = 0;
            snap_.autoCountHere = 0;
            return;
        }
        std::string cellSpec, worldSpec;
        std::int32_t cx = 0, cy = 0;
        snap_.locationName = PresetStore::DescribeCell(cell, cellSpec, worldSpec, cx, cy);
        snap_.isInterior = cell->IsInteriorCell();
        snap_.locationKey = snap_.isInterior ? cellSpec : std::format("{}@{},{}", worldSpec, cx, cy);
        snap_.locationEntries = PresetStore::Get().GetEntriesForLocation(snap_.locationKey);
        snap_.presetCountHere = MarkerManager::Get().CountPresetInCell(cell->GetFormID());
        snap_.autoCountHere = MarkerManager::Get().CountAutoInCell(cell->GetFormID());
        snap_.unsaved = PresetStore::Get().HasUnsavedChanges();
        snap_.canUndo = PresetStore::Get().CanUndo();
        snap_.canRedo = PresetStore::Get().CanRedo();
        if (!snap_.selectedPresetId.empty() && !PresetStore::Get().GetEntry(snap_.selectedPresetId).has_value()) {
            snap_.selectedPresetId.clear();
        }
    }

    void EditorMode::RefreshCurrentLocationMainThread()
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        RE::TESObjectCELL* target = (cell && cell->IsAttached())
            ? ResolveTargetCell(cell, player->GetPosition())
            : nullptr;
        std::scoped_lock lk(mutex_);
        RefreshLocationSnapshotLocked(target);
    }

    void EditorMode::TickCursorMainThread(float mx, float my, float vw, float vh)
    {
        tickPending_.store(false, std::memory_order_release);

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* world = cell ? cell->GetbhkWorld() : nullptr;
        if (!player || !cell || !cell->IsAttached() || !world) {
            return;
        }

        const auto cfg = Settings::Get().GetSnapshot();
        const EditorParams p = GetParams();

        RE::NiPoint3 origin{}, dir{};
        if (!ScreenPointToWorldRay(mx, my, vw, vh, origin, dir)) {
            return;
        }

        RE::NiPoint3 viewFwd{ 0.0f, 1.0f, 0.0f };
        if (RE::NiPoint3 flat{ dir.x, dir.y, 0.0f }; flat.Length() > 1e-3f) {
            flat.Unitize();
            viewFwd = flat;
        }

        const HoverHit hovered = FindHoveredMarker(mx, my, vw, vh);
        const std::uint32_t filter = SurfaceScanner::ResolveCollisionFilter(player);
        const auto hit = SurfaceScanner::CastSolidRay(
            world, filter, origin, origin + dir * std::max(p.reach, 4000.0f), cfg.allowTreeLean);

        bool hasPose = false;
        bool onSurface = false;
        RE::NiPoint3 pos{};
        RE::NiPoint3 surfacePt{};
        RE::NiPoint3 normal{ 0.0f, 1.0f, 0.0f };
        float floorZ = player->GetPosition().z;
        float yawRad = 0.0f;

        if (p.tool == EditorTool::kPlace) {
            hasPose = true;
            if (p.pinned) {
                pos = p.anchorPos + p.nudgeOffset + RE::NiPoint3{ 0.0f, 0.0f, p.lift };
                surfacePt = p.anchorSurfacePt + p.nudgeOffset + RE::NiPoint3{ 0.0f, 0.0f, p.lift };
                normal = p.anchorNormal;
                floorZ = p.anchorFloorZ + p.nudgeOffset.z + p.lift;
                yawRad = p.anchorYawRad + p.yawOffsetDeg * Math::kDegToRad;
                onSurface = p.anchorOnSurface;
            } else {
                onSurface = hit.hit && hit.distance <= p.reach;
                RE::NiPoint3 pt = onSurface ? hit.point : (origin + dir * p.reach);
                const RE::NiPoint3 n = onSurface ? hit.normal : RE::NiPoint3{ 0.0f, 0.0f, 1.0f };
                if (p.snap) {
                    pt.x = SnapVal(pt.x, cfg.editorGridStep);
                    pt.y = SnapVal(pt.y, cfg.editorGridStep);
                }

                const float yawOffsetRad = (p.snap ? SnapVal(p.yawOffsetDeg, cfg.editorRotStepDeg) : p.yawOffsetDeg) * Math::kDegToRad;
                const float camBackYaw = Math::HeadingYawFromDir(-viewFwd.x, -viewFwd.y);

                if (p.activeKind == MarkerKind::kSit) {
                    surfacePt = pt;
                    const float baseYaw = camBackYaw + yawOffsetRad;
                    yawRad = baseYaw;
                    const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
                    normal = Math::ToNi(fwd);
                    if (p.autoAlign && onSurface && n.z >= 0.65f) {
                        pos = { pt.x, pt.y, Math::SitMarkerZ(pt.z, cfg.seatZOffset) + p.lift };
                        const RE::NiPoint3 front{ pt.x + fwd.x * 26.0f, pt.y + fwd.y * 26.0f, pt.z };
                        const auto fHit = SurfaceScanner::CastSolidRay(
                            world, filter, { front.x, front.y, front.z + 24.0f }, { front.x, front.y, front.z - 96.0f }, false);
                        floorZ = fHit.hit ? fHit.point.z : (pt.z - 34.0f);
                    } else {
                        // Placing directly on floor or free space
                        floorZ = pt.z + p.lift;
                        pos = { pt.x, pt.y, floorZ };
                        surfacePt = { pt.x, pt.y, Math::SitSeatZFromMarkerZ(floorZ) };
                    }
                } else {
                    const float standOff = (p.activeKind == MarkerKind::kRailLean) ? cfg.railStandOffset : cfg.wallStandOffset;
                    if (p.autoAlign && onSurface && std::fabs(n.z) < 0.35f) {
                        const Math::Vec3 outN = Math::SafeNormalize({ n.x, n.y, 0.0f }, { 0.0f, 1.0f, 0.0f });
                        const float standX = pt.x + outN.x * standOff;
                        const float standY = pt.y + outN.y * standOff;
                        const auto fHit = SurfaceScanner::CastSolidRay(
                            world, filter, { standX, standY, pt.z + 40.0f }, { standX, standY, pt.z - 160.0f }, false);
                        floorZ = (fHit.hit ? fHit.point.z : (pt.z - 55.0f)) + p.lift;
                        pos = { standX, standY, floorZ };
                        surfacePt = { pt.x, pt.y, floorZ + 55.0f };
                        yawRad = Math::HeadingYawFromDir(outN.x, outN.y) + yawOffsetRad;
                        const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
                        normal = Math::ToNi(fwd);
                    } else {
                        floorZ = pt.z + p.lift;
                        pos = { pt.x, pt.y, floorZ };
                        yawRad = camBackYaw + yawOffsetRad;
                        const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
                        normal = Math::ToNi(fwd);
                        surfacePt = { pt.x - fwd.x * 18.0f, pt.y - fwd.y * 18.0f, floorZ + 55.0f };
                    }
                }
            }
        }

        RE::TESObjectCELL* targetCell = ResolveTargetCell(cell, hasPose ? pos : player->GetPosition());
        bool onNavMesh = false;
        float navDist = 0.0f;
        if (hasPose) {
            const Math::Vec3 fwd = Math::ForwardFromYaw(yawRad);
            const RE::NiPoint3 walkPt = (p.activeKind == MarkerKind::kSit)
                ? RE::NiPoint3{ pos.x + fwd.x * 26.0f, pos.y + fwd.y * 26.0f, floorZ }
                : RE::NiPoint3{ pos.x, pos.y, floorZ };
            const auto nav = NavMeshValidator::Get().FindNearestPoint(targetCell, walkPt, floorZ, cfg.maxNavMeshDist, 48.0f);
            onNavMesh = nav.found;
            navDist = nav.horizDist;
        }

        std::scoped_lock lk(mutex_);
        snap_.params = params_;
        snap_.hasPose = hasPose;
        snap_.onSurface = onSurface;
        snap_.onNavMesh = onNavMesh;
        snap_.navMeshDist = navDist;
        snap_.pos = pos;
        snap_.surfacePt = surfacePt;
        snap_.normal = normal;
        snap_.floorZ = floorZ;
        snap_.yawRad = yawRad;
        snap_.viewFwd = viewFwd;
        snap_.hoveredPresetId = hovered.presetId;
        snap_.hoveredMarkerID = hovered.found ? hovered.refID : 0;
        snap_.hoveredIsAuto = hovered.found && hovered.isAuto;
        RefreshLocationSnapshotLocked(targetCell);
    }

    void EditorMode::PlaceCurrentMainThread()
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        if (!cell || !cell->IsAttached()) {
            return;
        }
        EditorSnapshot s = GetSnapshot();
        if (!s.hasPose) {
            return;
        }
        auto* targetCell = ResolveTargetCell(cell, s.pos);
        PresetEntry e{};
        e.kind = s.params.activeKind;
        e.posX = s.pos.x;
        e.posY = s.pos.y;
        e.posZ = s.pos.z;
        e.yawDeg = WrapDeg(s.yawRad * Math::kRadToDeg);
        e.floorZ = s.floorZ;

        const std::string newId = PresetStore::Get().AddEntry(std::move(e), targetCell, true);
        if (!newId.empty()) {
            SetPinned(false);
            Notify(std::format("Placed {} marker", KindLabel(s.params.activeKind)));
        } else {
            Notify("Failed to place marker here");
        }
        RefreshCurrentLocationMainThread();
    }

    void EditorMode::DropToFloorMainThread()
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        auto* world = cell ? cell->GetbhkWorld() : nullptr;
        if (!player || !cell || !world) {
            return;
        }
        const std::uint32_t filter = SurfaceScanner::ResolveCollisionFilter(player);
        const EditorParams p = GetParams();

        if (p.tool == EditorTool::kPlace) {
            if (!p.pinned) {
                SetPinned(true);
            }
            const EditorSnapshot s = GetSnapshot();
            if (!s.hasPose) return;
            SurfaceScanner::EditorRayHit fHit{};
            if (s.params.activeKind == MarkerKind::kSit) {
                const Math::Vec3 fwd = Math::ForwardFromYaw(s.yawRad);
                const float ax = s.pos.x + fwd.x * 26.0f;
                const float ay = s.pos.y + fwd.y * 26.0f;
                const float topZ = std::max(Math::SitSeatZFromMarkerZ(s.pos.z), s.floorZ) + 48.0f;
                fHit = SurfaceScanner::CastSolidRay(
                    world, filter, { ax, ay, topZ }, { ax, ay, s.floorZ - 256.0f }, false);
            } else {
                fHit = SurfaceScanner::CastSolidRay(
                    world, filter, { s.pos.x, s.pos.y, s.pos.z + 96.0f }, { s.pos.x, s.pos.y, s.pos.z - 256.0f }, false);
            }
            if (!fHit.hit) {
                Notify("No floor below");
                return;
            }
            const float dz = fHit.point.z - s.floorZ;
            {
                std::scoped_lock lk(mutex_);
                params_.lift += dz;
                snap_.params = params_;
            }
            RefreshCurrentLocationMainThread();
            Notify("Dropped to floor");
            return;
        }

        const std::string selId = GetSnapshot().selectedPresetId;
        if (selId.empty()) return;
        const auto entryOpt = PresetStore::Get().GetEntry(selId);
        if (!entryOpt) return;
        const auto& e = *entryOpt;
        SurfaceScanner::EditorRayHit fHit{};
        if (e.kind == MarkerKind::kSit) {
            const Math::Vec3 fwd = Math::ForwardFromYaw(e.yawDeg * Math::kDegToRad);
            const float ax = e.posX + fwd.x * 26.0f;
            const float ay = e.posY + fwd.y * 26.0f;
            const float topZ = std::max(Math::SitSeatZFromMarkerZ(e.posZ), e.floorZ) + 48.0f;
            fHit = SurfaceScanner::CastSolidRay(
                world, filter, { ax, ay, topZ }, { ax, ay, e.floorZ - 256.0f }, false);
        } else {
            fHit = SurfaceScanner::CastSolidRay(
                world, filter, { e.posX, e.posY, e.posZ + 96.0f }, { e.posX, e.posY, e.posZ - 256.0f }, false);
        }
        if (!fHit.hit) {
            Notify("No floor below");
            return;
        }
        const float dz = fHit.point.z - e.floorZ;
        auto* targetCell = ResolveTargetCell(cell, { e.posX, e.posY, e.posZ + dz });
        PresetStore::Get().UpdateEntry(
            selId, e.kind, { e.posX, e.posY, e.posZ + dz }, e.yawDeg, fHit.point.z, targetCell, true);
        RefreshCurrentLocationMainThread();
        Notify("Dropped selected marker to floor");
    }

    void EditorMode::NudgeMainThread(float forward, float right, float up)
    {
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        if (!cell) return;
        const EditorSnapshot s = GetSnapshot();
        const RE::NiPoint3 fwd = s.viewFwd;
        const RE::NiPoint3 rgt{ fwd.y, -fwd.x, 0.0f };
        const RE::NiPoint3 delta = fwd * forward + rgt * right + RE::NiPoint3{ 0.0f, 0.0f, up };

        if (s.params.tool == EditorTool::kPlace) {
            if (!s.params.pinned) {
                SetPinned(true);
            }
            {
                std::scoped_lock lk(mutex_);
                if (params_.pinned) {
                    params_.nudgeOffset += delta;
                    snap_.params = params_;
                }
            }
            RefreshCurrentLocationMainThread();
            return;
        }

        if (s.selectedPresetId.empty()) return;
        const auto entryOpt = PresetStore::Get().GetEntry(s.selectedPresetId);
        if (!entryOpt) return;
        const auto& e = *entryOpt;
        const RE::NiPoint3 nextPos{ e.posX + delta.x, e.posY + delta.y, e.posZ + delta.z };
        auto* targetCell = ResolveTargetCell(cell, nextPos);
        PresetStore::Get().UpdateEntry(
            e.id, e.kind, nextPos, e.yawDeg, e.floorZ + delta.z, targetCell, true);
        RefreshCurrentLocationMainThread();
    }

    void EditorMode::QueueRefreshSnapshot()
    {
        QueueTask([this] { RefreshCurrentLocationMainThread(); });
    }

    void EditorMode::QueueCursorTick(float mx, float my, float vw, float vh)
    {
        if (tickPending_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        QueueTask([this, mx, my, vw, vh] {
            TickCursorMainThread(mx, my, vw, vh);
        });
    }

    void EditorMode::QueuePlaceCurrent()
    {
        QueueTask([this] { PlaceCurrentMainThread(); });
    }

    void EditorMode::QueueSelectAtCursor(float mx, float my, float vw, float vh)
    {
        QueueTask([this, mx, my, vw, vh] {
            const HoverHit hovered = FindHoveredMarker(mx, my, vw, vh);
            {
                std::scoped_lock lk(mutex_);
                snap_.selectedPresetId = hovered.presetId;
                snap_.hoveredPresetId = hovered.presetId;
                snap_.hoveredMarkerID = hovered.found ? hovered.refID : 0;
                snap_.hoveredIsAuto = hovered.found && hovered.isAuto;
            }
            if (!hovered.found) {
                Notify("Nothing under the cursor - click closer to a marker");
                return;
            }
            if (!hovered.isAuto) {
                return;
            }

            // Clicking an auto marker adopts just that one into an editable preset.
            // The rest of the cell, and its auto-scanning, are left alone.
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* cell = player ? ResolveTargetCell(player->GetParentCell(), hovered.pos) : nullptr;
            const std::string newId = cell
                ? PresetStore::Get().AdoptAutoMarker(cell, hovered.refID)
                : std::string{};
            if (newId.empty()) {
                Notify("Could not pin that marker - try again after it finishes loading", 4200);
                return;
            }
            {
                std::scoped_lock lk(mutex_);
                snap_.selectedPresetId = newId;
                snap_.hoveredPresetId = newId;
                snap_.hoveredIsAuto = false;
            }
            RefreshCurrentLocationMainThread();
            Notify("Pinned this marker - now editable, other markers untouched", 3200);
        });
    }

    void EditorMode::QueueNudge(float forward, float right, float up)
    {
        QueueTask([this, forward, right, up] { NudgeMainThread(forward, right, up); });
    }

    void EditorMode::QueueDropToFloor()
    {
        QueueTask([this] { DropToFloorMainThread(); });
    }

    void EditorMode::QueueDeleteHoveredOrSelected()
    {
        QueueTask([this] {
            std::string id;
            {
                std::scoped_lock lk(mutex_);
                id = !snap_.hoveredPresetId.empty() ? snap_.hoveredPresetId : snap_.selectedPresetId;
            }
            if (id.empty()) {
                bool pointingAtAuto = false;
                {
                    std::scoped_lock lk(mutex_);
                    pointingAtAuto = snap_.hoveredIsAuto;
                }
                Notify(pointingAtAuto
                    ? "That marker is auto-generated: press Capture first, then delete it"
                    : "Point at a marker to delete it", 4200);
                return;
            }
            if (PresetStore::Get().RemoveEntry(id, true)) {
                {
                    std::scoped_lock lk(mutex_);
                    if (snap_.selectedPresetId == id) snap_.selectedPresetId.clear();
                    if (snap_.hoveredPresetId == id) snap_.hoveredPresetId.clear();
                    snap_.hoveredMarkerID = 0;
                    snap_.hoveredIsAuto = false;
                }
                RefreshCurrentLocationMainThread();
                Notify("Deleted preset marker");
            }
        });
    }

    void EditorMode::QueueUpdateSelected(MarkerKind kind, const RE::NiPoint3& pos, float yawDeg, float floorZ, bool recordUndo)
    {
        const std::string id = GetSnapshot().selectedPresetId;
        if (id.empty()) return;
        QueueTask([this, id, kind, pos, yawDeg, floorZ, recordUndo] {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* cell = player ? player->GetParentCell() : nullptr;
            auto* targetCell = ResolveTargetCell(cell, pos);
            PresetStore::Get().UpdateEntry(id, kind, pos, yawDeg, floorZ, targetCell, recordUndo);
            RefreshCurrentLocationMainThread();
        });
    }

    void EditorMode::QueueRecordUndoStep(const std::string& id, const PresetEntry& before, const PresetEntry& after)
    {
        QueueTask([this, id, before, after] {
            PresetStore::Get().RecordPoseUndoStep(id, before, after);
            RefreshCurrentLocationMainThread();
        });
    }

    void EditorMode::QueueCaptureAutoMarkers()
    {
        QueueTask([this] {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* cell = player ? player->GetParentCell() : nullptr;
            if (!cell) return;
            const std::size_t n = PresetStore::Get().CaptureAutoMarkersInCell(cell);
            RefreshCurrentLocationMainThread();
            Notify(n > 0 ? std::format("Captured {} auto marker(s) into preset", n) : "No auto markers in this cell");
        });
    }

    void EditorMode::QueueClearLocationPreset()
    {
        QueueTask([this] {
            auto* player = RE::PlayerCharacter::GetSingleton();
            auto* cell = player ? player->GetParentCell() : nullptr;
            if (!cell) return;
            const std::size_t n = PresetStore::Get().ClearEntriesInCell(cell);
            {
                std::scoped_lock lk(mutex_);
                snap_.selectedPresetId.clear();
            }
            RefreshCurrentLocationMainThread();
            Notify(n > 0 ? std::format("Cleared {} preset marker(s) in this cell", n) : "No preset markers in this cell");
        });
    }

    void EditorMode::QueueSavePreset()
    {
        QueueTask([this] {
            std::string msg;
            PresetStore::Get().SaveAll(&msg);
            RefreshCurrentLocationMainThread();
            Notify(std::move(msg));
        });
    }

    void EditorMode::QueueUndo()
    {
        QueueTask([this] {
            if (PresetStore::Get().Undo()) {
                RefreshCurrentLocationMainThread();
                Notify("Undo");
            }
        });
    }

    void EditorMode::QueueRedo()
    {
        QueueTask([this] {
            if (PresetStore::Get().Redo()) {
                RefreshCurrentLocationMainThread();
                Notify("Redo");
            }
        });
    }

    void EditorMode::QueueInviteNpc()
    {
        QueueTask([this] {
            std::string msg;
            IdleDirector::Get().InviteNearestIdleNPC(msg);
            Notify(std::move(msg));
        });
    }

    void EditorMode::QueueModeChange(PlacementMode mode)
    {
        auto cfg = Settings::Get().GetSnapshot();
        cfg.placementMode = mode;
        Settings::Get().Apply(cfg);
        QueueTask([this, cfg] {
            PresetStore::Get().OnPlacementModeChanged(cfg);
            RefreshCurrentLocationMainThread();
        });
    }
}
