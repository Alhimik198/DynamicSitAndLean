#include "PCH.h"
#include "Telemetry.h"

#include "Version.h"

#include "AI/IdleDirector.h"
#include "Core/MathUtils.h"
#include "Core/TextUtils.h"
#include "Physics/SurfaceScanner.h"
#include "World/MarkerManager.h"
#include "World/WaterQuery.h"
#include "World/NavMeshValidator.h"

#include <nlohmann/json.hpp>

namespace DynamicSitAndLean
{
    namespace
    {
        constexpr float kRefreshIntervalSec = 0.25f;

        const char* KindName(MarkerKind k) noexcept
        {
            switch (k) {
            case MarkerKind::kSit: return "sit";
            case MarkerKind::kWallLean: return "wall";
            case MarkerKind::kRailLean: return "rail";
            }
            return "sit";
        }

        const char* SourceName(MarkerSource s) noexcept
        {
            return (s == MarkerSource::kPreset) ? "preset" : "auto";
        }

        nlohmann::json Point(const RE::NiPoint3& p)
        {
            return nlohmann::json{ { "x", p.x }, { "y", p.y }, { "z", p.z } };
        }

        std::string CellName(RE::TESObjectCELL* cell)
        {
            if (!cell) {
                return {};
            }
            const char* n = cell->GetName();
            if (n && *n) {
                return n;
            }
            const char* e = cell->GetFormEditorID();
            return (e && *e) ? e : std::string{};
        }

        // The INI names a tester is most likely to sweep. Deliberately not every
        // field of SettingsData: a typo in a name must fail loudly, not silently
        // write some unrelated knob.
        bool ApplyOption(SettingsData& d, std::string_view key, float v) noexcept
        {
            // Geometry
            if (key == "fminsitheight") { d.minSitHeight = v; return true; }
            if (key == "fmaxsitheight") { d.maxSitHeight = v; return true; }
            if (key == "fseatzoffset") { d.seatZOffset = v; return true; }
            if (key == "fseatedgeinset") { d.seatEdgeInset = v; return true; }
            if (key == "fmaxseatslopedeg") { d.maxSeatSlopeDeg = v; return true; }
            if (key == "fminheadroom") { d.minHeadroom = v; return true; }
            if (key == "fwallstandoffset") { d.wallStandOffset = v; return true; }
            if (key == "frailstandoffset") { d.railStandOffset = v; return true; }
            if (key == "fminrailheight") { d.minRailHeight = v; return true; }
            if (key == "fmaxrailheight") { d.maxRailHeight = v; return true; }
            if (key == "fmaxwalltiltdeg") { d.maxWallTiltDeg = v; return true; }
            if (key == "fminpassageclearance") { d.minPassageClearance = v; return true; }
            // Filters
            if (key == "fminmarkerspacing") { d.minMarkerSpacing = v; return true; }
            if (key == "fminvanillamarkerdist") { d.minVanillaMarkerDist = v; return true; }
            if (key == "fmindoordist") { d.minDoorDist = v; return true; }
            if (key == "brequirenavmesh") { d.requireNavMesh = (v != 0.0f); return true; }
            if (key == "fmaxnavmeshdist") { d.maxNavMeshDist = v; return true; }
            if (key == "ballowinteriors") { d.allowInteriors = (v != 0.0f); return true; }
            if (key == "ballowexteriors") { d.allowExteriors = (v != 0.0f); return true; }
            // General / budget
            if (key == "fscanradius") { d.scanRadius = v; return true; }
            if (key == "fdespawnradius") { d.despawnRadius = v; return true; }
            if (key == "imaxactivemarkers") { d.maxActiveMarkers = static_cast<int>(v); return true; }
            if (key == "imaxmarkerspercell") { d.maxMarkersPerCell = static_cast<int>(v); return true; }
            if (key == "iraybudgetperframe") { d.rayBudgetPerFrame = static_cast<int>(v); return true; }
            if (key == "fscancooldownsec") { d.scanCooldownSec = v; return true; }
            if (key == "benablesit") { d.enableSit = (v != 0.0f); return true; }
            if (key == "benablewalllean") { d.enableWallLean = (v != 0.0f); return true; }
            if (key == "benableraillean") { d.enableRailLean = (v != 0.0f); return true; }
            if (key == "ballowtreelean") { d.allowTreeLean = (v != 0.0f); return true; }
            if (key == "bdebuglog") { d.debugLog = (v != 0.0f); return true; }
            // Director
            if (key == "fdirectorreach") { d.directorReach = v; return true; }
            if (key == "fdirectorchance") { d.directorChance = v; return true; }
            if (key == "fnpcidledelaysec") { d.npcIdleDelaySec = v; return true; }
            if (key == "fnpccooldownsec") { d.npcCooldownSec = v; return true; }
            if (key == "imaxdirectednpcs") { d.maxDirectedNPCs = static_cast<int>(v); return true; }
            return false;
        }
    }

    Telemetry& Telemetry::Get()
    {
        static Telemetry instance;
        return instance;
    }

    void Telemetry::QueueRescan()
    {
        std::scoped_lock lk(queueMutex_);
        queue_.push_back(Command{ Command::Kind::kRescan, 0, 0, {}, 0.0f });
    }

    void Telemetry::QueueUseMarker(int index, std::uint32_t npcFormID)
    {
        std::scoped_lock lk(queueMutex_);
        queue_.push_back(Command{ Command::Kind::kUseMarker, index, npcFormID, {}, 0.0f });
    }

    void Telemetry::QueueSetOption(std::string name, float value)
    {
        std::scoped_lock lk(queueMutex_);
        queue_.push_back(Command{ Command::Kind::kSetOption, 0, 0, std::move(name), value });
    }

    int Telemetry::CopyJson(char* buf, int size) const
    {
        std::scoped_lock lk(jsonMutex_);
        const int needed = static_cast<int>(json_.size());
        if (!buf || size <= needed) {
            // Nothing is written unless the whole document plus its NUL fits.
            return needed;
        }
        std::memcpy(buf, json_.data(), json_.size());
        buf[json_.size()] = '\0';
        return needed;
    }

    void Telemetry::RunCommand(const Command& cmd, const SettingsData& cfg)
    {
        switch (cmd.kind) {
        case Command::Kind::kRescan: {
            MarkerManager::Get().ClearAutoMarkers(true);
            MarkerManager::Get().InvalidateAllCellCaches();
            NavMeshValidator::Get().Clear();
            SurfaceScanner::Get().Reset();
            std::scoped_lock lk(lastUseMutex_);
            lastUse_ = "rescan: auto markers cleared, tiles invalidated";
            break;
        }
        case Command::Kind::kUseMarker: {
            RE::FormID refID = 0;
            if (cmd.index >= 0 && static_cast<std::size_t>(cmd.index) < indexToRefID_.size()) {
                refID = indexToRefID_[static_cast<std::size_t>(cmd.index)];
            }
            std::string msg;
            if (refID == 0) {
                msg = std::format("index {} is outside the last snapshot ({} markers)",
                    cmd.index, indexToRefID_.size());
            } else if (!IdleDirector::Get().ForceUseMarker(cmd.formID, refID, msg)) {
                msg = std::format("failed: {}", msg);
            }
            std::scoped_lock lk(lastUseMutex_);
            lastUse_ = std::move(msg);
            break;
        }
        case Command::Kind::kSetOption: {
            std::string key = cmd.name;
            std::ranges::transform(key, key.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            SettingsData d = Settings::Get().GetSnapshot();
            std::string msg;
            if (ApplyOption(d, key, cmd.value)) {
                // Apply() clamps, bumps the version and marks tiles dirty when the
                // change affects scanning, so a threshold sweep rescans by itself.
                Settings::Get().Apply(d);
                msg = std::format("set {} = {:.3f} (memory only)", cmd.name, cmd.value);
            } else {
                msg = std::format("unknown option '{}'", cmd.name);
            }
            std::scoped_lock lk(lastUseMutex_);
            lastUse_ = std::move(msg);
            break;
        }
        }
        (void)cfg;
    }

    void Telemetry::Tick(float dtSec, const SettingsData& cfg)
    {
        std::vector<Command> pending;
        {
            std::scoped_lock lk(queueMutex_);
            pending.swap(queue_);
        }
        for (const auto& c : pending) {
            RunCommand(c, cfg);
        }

        refreshTimer_ -= dtSec;
        if (!pending.empty()) {
            refreshTimer_ = 0.0f;  // a command just changed something: refresh now
        }
        if (refreshTimer_ > 0.0f) {
            return;
        }
        refreshTimer_ = kRefreshIntervalSec;
        RebuildJson(cfg);
    }

    void Telemetry::RebuildJson(const SettingsData& cfg)
    {
        nlohmann::json root;
        // Was a literal "1.3.0" and went stale nine versions ago.
        root["version"] = std::string{ Version::STRING };
        root["snapshot"] = ++snapshotCounter_;
        root["ready"] = true;

        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        nlohmann::json cellJson;
        cellJson["formId"] = cell ? cell->GetFormID() : 0;
        cellJson["name"] = CellName(cell);
        cellJson["interior"] = cell ? cell->IsInteriorCell() : false;
        if (player) {
            cellJson["player"] = Point(player->GetPosition());
        }
        root["cell"] = std::move(cellJson);

        // --- Markers -------------------------------------------------------
        const auto markers = MarkerManager::Get().GetSnapshot();
        const auto nowMs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());

        indexToRefID_.clear();
        indexToRefID_.reserve(markers.size());
        nlohmann::json arr = nlohmann::json::array();
        int inThisCell = 0;
        for (std::size_t i = 0; i < markers.size(); ++i) {
            const auto& m = markers[i];
            indexToRefID_.push_back(m.refID);
            if (cell && m.cellID == cell->GetFormID()) {
                ++inThisCell;
            }

            nlohmann::json j;
            j["index"] = static_cast<int>(i);
            j["kind"] = KindName(m.kind);
            j["source"] = SourceName(m.source);
            // There is no persistent "candidate" object: a spot either becomes a
            // marker or is rejected, and the rejections are listed below.
            j["state"] = m.blocked ? "blocked"
                : static_cast<bool>(m.occupiedBy) ? "occupied"
                : (static_cast<bool>(m.reservedBy) && nowMs < m.reservedUntilMs) ? "reserved"
                : "active";
            j["pos"] = Point(m.pos);
            j["yaw"] = m.yaw;
            j["yawDeg"] = std::fmod(m.yaw * Math::kRadToDeg + 360.0f, 360.0f);
            j["floorZ"] = m.floorZ;
            if (m.kind == MarkerKind::kSit) {
                j["seatZ"] = Math::SitSeatZFromMarkerZ(m.pos.z);
                j["seatHeightAboveFloor"] = m.surfaceHeight;
            } else {
                j["surfacePt"] = Point(m.surfacePt);
                j["normal"] = Point(m.normal);
                j["surfaceHeight"] = m.surfaceHeight;
            }
            j["refId"] = m.refID;
            j["cellId"] = m.cellID;
            j["spaceId"] = m.spaceID;
            if (!m.presetId.empty()) {
                j["presetId"] = m.presetId;
            }
            // The object the validating ray landed on. Empty for markers restored
            // from a save or placed by hand: nothing was traced for those.
            j["hit"] = nlohmann::json{
                { "refId", m.hitRefID },
                { "baseId", m.hitBaseID },
                { "formType", m.hitFormType },
                { "name", m.hitName },
                { "model", m.hitModel }
            };
            // Flags of the navmesh triangle under the approach point, raw. Asked
            // for by a live test looking for a water bit; CommonLibSSE names none,
            // so the number is reported and nothing is inferred from it.
            j["navFlags"] = m.navFlags;
            // Switched off because an object stands where the pose would be. The
            // marker and its preset are kept, so this can go back to null by itself
            // once the object is moved.
            j["blocked"] = m.blocked;
            if (m.blocked) {
                j["blockedBy"] = nlohmann::json{
                    { "refId", m.blockedByRefID },
                    { "name", m.blockedByName },
                    { "zone", m.blockedZone }
                };
            } else {
                j["blockedBy"] = nullptr;
            }
            // Not measured: reporting a number here would mean firing extra rays,
            // which would change what the scan costs. Left explicit rather than faked.
            j["clearance"] = nullptr;
            if (static_cast<bool>(m.occupiedBy)) {
                j["occupant"] = m.occupantName;
            }
            if (static_cast<bool>(m.reservedBy)) {
                j["reservedFor"] = m.reservedName;
                j["reservedNpcId"] = m.reservedNpcID;
            }
            arr.push_back(std::move(j));
        }
        root["markers"] = std::move(arr);
        {
            int blockedBody = 0;
            int blockedTop = 0;
            for (const auto& m : markers) {
                if (!m.blocked) {
                    continue;
                }
                // "body" and "feet" are where the person is; "seat" and "hands" are
                // the surface they would use.
                if (m.blockedZone == "body" || m.blockedZone == "feet") {
                    ++blockedBody;
                } else {
                    ++blockedTop;
                }
            }
            root["smallStaticObstacles"] = MarkerManager::Get().GetSmallStaticObstacleCount();
            root["blockedBody"] = blockedBody;
            root["blockedTop"] = blockedTop;
        }

        // --- Scanning ------------------------------------------------------
        const auto stats = SurfaceScanner::Get().GetStatsSnapshot();
        nlohmann::json scanning;
        scanning["pendingProbes"] = stats.pendingProbes;
        scanning["scannedTiles"] = stats.scannedTiles;
        scanning["busy"] = stats.pendingProbes > 0;
        scanning["lastScanMs"] = stats.lastScanMs;
        scanning["rayBudgetPerFrame"] = cfg.rayBudgetPerFrame;
        scanning["scanRadius"] = cfg.scanRadius;
        root["scanning"] = std::move(scanning);

        nlohmann::json rejects;
        for (const auto& [name, count] : stats.rejectCounts) {
            rejects[name] = count;
        }
        root["rejectCounts"] = std::move(rejects);

        nlohmann::json log = nlohmann::json::array();
        for (const auto& r : SurfaceScanner::Get().GetRejectLogSnapshot()) {
            log.push_back(nlohmann::json{
                { "kind", KindName(r.kind) },
                { "reason", r.reason ? r.reason : "" },
                { "detail", r.detail },
                { "pos", Point(r.pos) },
                { "ageMs", (nowMs > r.timestampMs) ? (nowMs - r.timestampMs) : 0 } });
        }
        root["recentRejects"] = std::move(log);

        // What the "hazard" rejects were actually about. A live test counted 594 of
        // them in Riverwood with nothing to name the cause.
        {
            nlohmann::json haz = nlohmann::json::array();
            for (const auto& [name, n] : SurfaceScanner::Get().GetTopHazardObjects(10)) {
                haz.push_back(nlohmann::json{ { "object", name }, { "count", n } });
            }
            root["topHazardObjects"] = std::move(haz);
        }

        // --- Water surfaces -------------------------------------------------
        // Every water surface the engine has loaded, so a water rejection can be
        // checked against the thing that caused it.
        {
            nlohmann::json waters = nlohmann::json::array();
            for (const auto& s : WaterQuery::Get().GetSurfaces()) {
                waters.push_back(nlohmann::json{
                    { "index", s.index },
                    { "name", s.name },
                    { "min", nlohmann::json::array({ s.minX, s.minY, s.minZ }) },
                    { "max", nlohmann::json::array({ s.maxX, s.maxY, s.maxZ }) },
                    { "plane", nlohmann::json::array({ s.nx, s.ny, s.nz, s.constant }) },
                    { "hasPlane", s.hasPlane } });
            }
            nlohmann::json water;
            water["surfaces"] = std::move(waters);
            water["skippedNoBounds"] = WaterQuery::Get().SkippedNoBoundsCount();
            water["minDepth"] = 24.0f;
            root["water"] = std::move(water);
        }

        // --- Caps ----------------------------------------------------------
        nlohmann::json caps;
        caps["maxActiveMarkers"] = cfg.maxActiveMarkers;
        caps["maxMarkersPerCell"] = cfg.maxMarkersPerCell;
        caps["activeTotal"] = static_cast<int>(markers.size());
        caps["activeInCell"] = inThisCell;
        caps["atGlobalCap"] = static_cast<int>(markers.size()) >= cfg.maxActiveMarkers;
        caps["atCellCap"] = inThisCell >= cfg.maxMarkersPerCell;
        // Markers belonging to cells other than the player's. After a fast travel
        // these linger until the despawn radius evicts them, which is why a reader
        // can see a list that looks like the previous location.
        caps["markersInOtherCells"] = static_cast<int>(markers.size()) - inThisCell;
        root["caps"] = std::move(caps);

        // --- Director --------------------------------------------------------
        const auto diag = IdleDirector::Get().GetDiagSnapshot();
        nlohmann::json dir;
        dir["mode"] = (cfg.directorMode == DirectorMode::kHybridDirector) ? "hybrid" : "nativeSandboxOnly";
        dir["reach"] = cfg.directorReach;
        dir["chance"] = cfg.directorChance;
        dir["windowSec"] = diag.elapsedSec;
        dir["highActors"] = diag.highActors;
        dir["eligible"] = diag.eligible;
        dir["invited"] = diag.invited;
        dir["guided"] = diag.guided;
        dir["eligibleDistinct"] = diag.distinctEligible;
        dir["skipAtLimit"] = diag.atLimit;
        dir["skipOnCooldown"] = diag.onCooldown;
        dir["skipNotIdleYet"] = diag.notIdleYet;
        dir["maxIdleSec"] = diag.maxIdleSec;
        {
            const auto w = IdleDirector::Get().GetWalkSnapshot();
            dir["walk"] = nlohmann::json{
                { "assigned", w.assigned },
                { "replaced", w.replaced },
                { "reassigned", w.reassigned },
                { "arrived", w.arrived },
                { "timedOut", w.timedOut },
                { "gaveUp", w.gaveUp },
                { "lastReplacedBy", w.lastReplacedBy }
            };
        }
        dir["directFail"] = diag.directFail;
        dir["failSamples"] = diag.sampleFails;
        dir["idleDelaySec"] = cfg.npcIdleDelaySec;
        dir["cooldownSec"] = cfg.npcCooldownSec;
        dir["maxDirected"] = cfg.maxDirectedNPCs;
        dir["skipPackage"] = diag.pkgSkip;
        dir["skipOther"] = diag.otherSkip;
        dir["packageSamples"] = diag.samplePkgRejects;
        dir["skipNoMarker"] = diag.noMarker;
        dir["skipNoLos"] = diag.noLos;
        dir["skipChance"] = diag.chanceSkip;
        dir["activeNow"] = IdleDirector::Get().GetDirectedCount();
        root["director"] = std::move(dir);

        {
            std::scoped_lock lk(lastUseMutex_);
            root["lastUse"] = lastUse_;
        }

        // Never let serialisation throw. Every game-provided string is converted to
        // UTF-8 where it is captured, but this report also carries names from other
        // plugins and from files, and one bad byte used to crash the game from here:
        // nlohmann threw type_error.316 out of the main thread. Replacing a bad
        // sequence costs one glyph; throwing costs the session.
        std::string dumped;
        try {
            dumped = root.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        } catch (const std::exception& e) {
            dumped = std::string{ R"({"error":"telemetry serialisation failed: )" } +
                     SanitizeUtf8(e.what()) + R"("})";
        }
        std::scoped_lock lk(jsonMutex_);
        json_ = std::move(dumped);
    }
}

// --- C exports for ctypes ---------------------------------------------------
// Called from a foreign thread. Each one only locks a mutex or pushes a command;
// none of them touches a game object.

extern "C" __declspec(dllexport) int DSL_GetMarkersJson(char* buf, int size)
{
    return DynamicSitAndLean::Telemetry::Get().CopyJson(buf, size);
}

extern "C" __declspec(dllexport) int DSL_Rescan()
{
    DynamicSitAndLean::Telemetry::Get().QueueRescan();
    return 1;
}

extern "C" __declspec(dllexport) int DSL_UseMarker(int index, unsigned int formId)
{
    DynamicSitAndLean::Telemetry::Get().QueueUseMarker(index, formId);
    return 1;
}

extern "C" __declspec(dllexport) int DSL_SetOption(const char* name, float value)
{
    if (!name || !*name) {
        return 0;
    }
    DynamicSitAndLean::Telemetry::Get().QueueSetOption(name, value);
    return 1;
}
