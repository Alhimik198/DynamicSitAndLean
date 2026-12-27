#pragma once

#include "Core/Settings.h"

namespace DynamicSitAndLean
{
    enum class RejectReason : std::uint8_t
    {
        kSideSlope = 0,
        kHazard,
        kNoTop,
        kHeight,
        kSlope,
        kUneven,
        kHeadroom,
        kNoApproach,
        kWater,
        kBlocked,
        kTilt,
        kUnevenWall,
        kNoFloor,
        kLedgeDrop,
        kNarrow,
        kSolidWall,
        kNoRailTop,
        kShortRail,
        kSpacing,
        kVanilla,
        kDoor,
        kFire,
        kBulky,
        kCluttered,
        kNoNavMesh,
        kNavMeshBlocked,
        kFiltered,
        kCount
    };

    struct CandidateSpot
    {
        MarkerKind   kind{ MarkerKind::kSit };
        RE::NiPoint3 markerPos{};
        float        yaw{ 0.0f };
        RE::NiPoint3 surfacePt{};
        RE::NiPoint3 normal{};
        float        surfaceHeight{ 0.0f };
        float        floorZ{ 0.0f };

        // What the validating ray actually landed on. Carried through to the
        // marker purely so telemetry can say which object a spot came from -
        // it takes part in no placement decision.
        RE::FormID   hitRefID{ 0 };
        RE::FormID   hitBaseID{ 0 };
        std::uint8_t hitFormType{ 0 };
        std::string  hitName;
        std::string  hitModel;
        std::uint16_t navFlags{ 0 };
    };

    struct RejectedProbe
    {
        MarkerKind    kind{ MarkerKind::kSit };
        RE::NiPoint3  pos{};
        RE::NiPoint3  normal{};
        const char*   reason{ "" };
        // The filter's own words where it had any, e.g. which water surface and at
        // what heights. The bare reason name was not enough to tell a correct
        // rejection from a false one.
        std::string   detail;
        std::uint64_t timestampMs{ 0 };
    };

    struct ScanStats
    {
        double                    lastScanMs{ 0.0 };
        std::size_t               pendingProbes{ 0 };
        std::size_t               scannedTiles{ 0 };
        std::map<std::string, int> rejectCounts;
    };

    // Snapshot of a cell taken while it is still valid in the detach event sink,
    // so the main thread can purge world-space tiles that the cell covered.
    struct CellDetachInfo
    {
        RE::FormID   cellID{ 0 };
        RE::FormID   spaceID{ 0 };
        std::int32_t cellX{ 0 };
        std::int32_t cellY{ 0 };
        bool         interior{ true };
    };

    // Tiles are keyed by world space (worldspace FormID in exteriors, cell FormID in
    // interiors) so crossing a 4096-unit cell boundary does not invalidate the cache.
    RE::FormID    SpaceIdOfCell(RE::TESObjectCELL* cell) noexcept;
    CellDetachInfo MakeCellDetachInfo(RE::TESObjectCELL* cell) noexcept;

    class SurfaceScanner
    {
    public:
        static SurfaceScanner& Get();

        // Main-thread time-sliced scan using cfg.rayBudgetPerFrame.
        void Update(float dtSec, const SettingsData& cfg);

        // Reset tile cache & probe queue (used on UI "Rescan Now", settings change, or revert).
        void Reset();
        void OnCellDetached(const CellDetachInfo& info);
        void InvalidateTileAt(RE::FormID spaceID, const RE::NiPoint3& worldPos);

        // Enqueue an object-guided probe around a plausible prop/static.
        void EnqueueObjectAnchor(RE::TESObjectCELL* cell, const RE::NiPoint3& pos, float approxHeight);

        // Read-only snapshots for Debug & Visualizer UI.
        std::vector<RejectedProbe> GetRejectedSnapshot() const;
        ScanStats                  GetStatsSnapshot() const;

        // Last rejections, kept regardless of the debug-draw settings, for the
        // telemetry export. GetRejectedSnapshot above stays tied to bDebugDraw
        // because it feeds the in-world markers.
        static constexpr std::size_t kRejectLogSize = 200;
        std::vector<RejectedProbe> GetRejectLogSnapshot() const;
        // The objects behind "hazard" rejects, most frequent first. A live test saw
        // 594 of them in one village with no idea what was causing them.
        std::vector<std::pair<std::string, int>> GetTopHazardObjects(std::size_t count) const;
        bool                       IsQueueBusy() const;
        std::size_t                PendingProbeCount() const;

        // Shared raycast helper (also used by IdleDirector line-of-sight check).
        static bool IsLineClear(
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            const RE::NiPoint3& from,
            const RE::NiPoint3& to);

        static std::uint32_t ResolveCollisionFilter(RE::Actor* actor);

        // Editor raycast helper reusing the same solid/piercable layer filtering.
        struct EditorRayHit
        {
            bool               hit{ false };
            RE::NiPoint3       point{};
            RE::NiPoint3       normal{ 0.0f, 0.0f, 1.0f };
            float              distance{ 0.0f };
            // What the ray landed on. A preset marker records no support of its own,
            // so this is the only way to know that the chest under a seat is the seat
            // rather than an object in the way of it.
            RE::TESObjectREFR* ref{ nullptr };
        };

        static EditorRayHit CastSolidRay(
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            const RE::NiPoint3& from,
            const RE::NiPoint3& to,
            bool allowTrees);

    private:
        struct TileKey
        {
            RE::FormID   spaceID{ 0 };
            std::int32_t tx{ 0 };
            std::int32_t ty{ 0 };
            bool operator==(const TileKey& o) const noexcept
            {
                return spaceID == o.spaceID && tx == o.tx && ty == o.ty;
            }
        };

        struct TileKeyHash
        {
            std::size_t operator()(const TileKey& k) const noexcept
            {
                std::size_t h = std::hash<std::uint32_t>{}(k.spaceID);
                h ^= std::hash<std::int32_t>{}(k.tx) + 0x9e3779b9 + (h << 6) + (h >> 2);
                h ^= std::hash<std::int32_t>{}(k.ty) + 0x9e3779b9 + (h << 6) + (h >> 2);
                return h;
            }
        };

        // Which validation chains of a probe have already run, so a task re-queued
        // because the frame's ray budget ran out resumes instead of repeating work.
        enum ProbeStage : std::uint8_t
        {
            kStageSit = 1 << 0,
            kStageRail = 1 << 1,
            kStageWall = 1 << 2
        };

        struct ProbeTask
        {
            RE::FormID    cellID{ 0 };
            RE::NiPoint3  origin{};
            float         floorZ{ 0.0f };
            float         dirX{ 0.0f };
            float         dirY{ 0.0f };
            float         maxLen{ 115.0f };
            bool          isFloorSeed{ false };
            bool          isAnchorProbe{ false };
            bool          hasTile{ false };
            TileKey       tile{};
            std::uint8_t  doneStages{ 0 };
        };

        struct RayHit
        {
            bool               hit{ false };
            RE::COL_LAYER      layer{ RE::COL_LAYER::kUnidentified };
            RE::NiPoint3       point{};
            RE::NiPoint3       normal{};
            float              distance{ 0.0f };
            RE::TESObjectREFR* ref{ nullptr };
        };

        SurfaceScanner() = default;

        void EnqueueTilesAround(RE::TESObjectCELL* cell, const RE::NiPoint3& center, const SettingsData& cfg);

        // Tile bookkeeping: a tile counts as scanned only once every probe it spawned
        // has actually executed; a dropped probe releases the tile for a later retry.
        void MarkTileDone(const ProbeTask& task);
        void ReleaseTile(const ProbeTask& task);

        void RecordReject(
            MarkerKind kind,
            const RE::NiPoint3& pos,
            const RE::NiPoint3& normal,
            RejectReason reason,
            const SettingsData& cfg,
            const char* detail = nullptr);
        void PruneRejected(std::uint64_t nowMs);

        static bool IsRefHazardOrFurniture(RE::TESObjectREFR* ref) noexcept;
        static RayHit RayCastSolid(
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            const RE::NiPoint3& from,
            const RE::NiPoint3& to,
            bool allowTrees,
            int& rayCounter);
        static bool IsRayClearCounted(
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            const RE::NiPoint3& from,
            const RE::NiPoint3& to,
            int& rayCounter);

        bool ValidateNavMeshReachability(
            RE::TESObjectCELL* cell,
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            MarkerKind kind,
            const RE::NiPoint3& walkPt,
            const RE::NiPoint3& normal,
            const SettingsData& cfg,
            int& rayCounter,
            // Flags of the navmesh triangle under the approach point. Reported, not
            // acted on: CommonLibSSE names seven of the sixteen bits and none is
            // water, so whether a water bit exists here is a question for a live
            // test, not something to guess at.
            std::uint16_t* outNavFlags = nullptr);

        bool TryValidateSit(
            RE::TESObjectCELL* cell,
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            float floorZ,
            const RayHit& sideHit,
            const SettingsData& cfg,
            int& rayCounter,
            CandidateSpot& outSpot);

        bool TryValidateWallLean(
            RE::TESObjectCELL* cell,
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            float floorZ,
            const RayHit& wallHit,
            const SettingsData& cfg,
            int& rayCounter,
            CandidateSpot& outSpot);

        bool TryValidateRailLean(
            RE::TESObjectCELL* cell,
            RE::bhkWorld* world,
            std::uint32_t filterInfo,
            float floorZ,
            const RayHit& railHit,
            const SettingsData& cfg,
            int& rayCounter,
            CandidateSpot& outSpot);

        // false = enqueued but not yet probed, true = fully probed.
        std::unordered_map<TileKey, bool, TileKeyHash> tileState_;
        std::deque<ProbeTask>                    probeQueue_;
        std::vector<ProbeTask>                   seedChildren_;
        float                                    cooldownTimer_{ 0.0f };
        RE::FormID                               lastPlayerCell_{ 0 };
        bool                                     wasQueueBusy_{ false };
        RE::FormID                               lastSettledCell_{ 0 };
        int                                      lastSettledAuto_{ -1 };
        int                                      lastSettledPreset_{ -1 };
        std::uint64_t                            lastSettledLogMs_{ 0 };

        mutable std::mutex                                                 statsMutex_;
        std::atomic<bool>                                                  hasRejected_{ false };
        std::unordered_map<std::string, int> hazardObjects_;
        std::deque<RejectedProbe>                                          rejected_;
        std::deque<RejectedProbe>                                          rejectLog_;
        double                                                             lastScanMs_{ 0.0 };
        std::size_t                                                        pendingProbes_{ 0 };
        std::size_t                                                        scannedTileCount_{ 0 };
        std::array<int, static_cast<std::size_t>(RejectReason::kCount)>    rejectArray_{};
    };
}
