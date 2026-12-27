#pragma once

#include "Core/Settings.h"
#include "Physics/SurfaceScanner.h"
#include "World/SpotClearance.h"

namespace DynamicSitAndLean
{
    enum class MarkerSource : std::uint8_t
    {
        kAuto = 0,
        kPreset = 1
    };

    struct ActiveMarker
    {
        RE::FormID          refID{ 0 };
        RE::ObjectRefHandle handle{};
        RE::FormID          cellID{ 0 };
        RE::FormID          spaceID{ 0 };  // worldspace (exterior) or cell (interior) — tile cache key
        MarkerKind          kind{ MarkerKind::kSit };
        MarkerSource        source{ MarkerSource::kAuto };
        std::string         presetId;
        RE::NiPoint3        pos{};
        RE::NiPoint3        surfacePt{};
        RE::NiPoint3        normal{};
        float               yaw{ 0.0f };
        float               surfaceHeight{ 0.0f };
        float               floorZ{ 0.0f };
        RE::FormID          hitRefID{ 0 };
        RE::FormID          hitBaseID{ 0 };
        std::uint8_t        hitFormType{ 0 };
        std::string         hitName;
        std::string         hitModel;
        std::uint16_t       navFlags{ 0 };
        std::uint64_t       createdMs{ 0 };
        std::uint64_t       lastUsedMs{ 0 };
        RE::ObjectRefHandle occupiedBy{};
        std::string         occupantName;
        RE::ObjectRefHandle reservedBy{};
        RE::FormID          reservedNpcID{ 0 };
        std::uint64_t       reservedUntilMs{ 0 };
        std::string         reservedName;

        // An object stands where this pose would be. The marker keeps its place and
        // its preset: it is switched off, not deleted, and comes back when the
        // object is moved away. A preset the person placed by hand is blocked too,
        // but the editor shows why rather than quietly dropping it.
        bool                blocked{ false };
        RE::FormID          blockedByRefID{ 0 };
        std::string         blockedByName;
        std::string         blockedZone;
        std::uint64_t       nextClearCheckMs{ 0 };
    };

    class MarkerManager
    {
    public:
        static constexpr std::uint32_t kSerializationID = 'DSAL';
        static constexpr std::uint32_t kRecordType = 'MRKS';
        static constexpr std::uint32_t kRecordVersion = 1;

        static constexpr RE::FormID kSitBaseID = 0x00037A1E;   // InvisibleChairMarkerF
        static constexpr RE::FormID kWallBaseID = 0x00052FF5;  // WallLeanMarker
        static constexpr RE::FormID kRailBaseID = 0x00070EA1;  // RailLeanMarker

        static MarkerManager& Get();

        bool ResolveBaseForms();
        void EnsureCellCache(RE::TESObjectCELL* cell, SurfaceScanner* scanner = nullptr);
        void EnsureNearbyCellCaches(
            RE::TESObjectCELL* originCell,
            const RE::NiPoint3& pos,
            float radius,
            SurfaceScanner* scanner = nullptr);
        void InvalidateCellCache(RE::FormID cellID);
        void InvalidateAllCellCaches();

        bool CanAcceptMoreMarkers(RE::TESObjectCELL* cell, const SettingsData& cfg) const;
        bool CanAcceptOrEvict(RE::TESObjectCELL* cell, const RE::NiPoint3& playerPos, const SettingsData& cfg) const;
        // Uniform grid over marker positions, so a spacing check looks at the few
        // markers that could actually be in range instead of every active marker.
        // Cell size must stay >= the largest query radius (fMinMarkerSpacing is
        // clamped to 300) for a 3x3 neighbourhood to be complete; the query derives
        // its ring from the radius anyway, so a smaller size stays correct.
        static constexpr float kSpotGridSize = 320.0f;

        struct SpotKey
        {
            RE::FormID   spaceID{ 0 };
            std::int32_t gx{ 0 };
            std::int32_t gy{ 0 };

            bool operator==(const SpotKey&) const noexcept = default;
        };

        struct SpotKeyHash
        {
            std::size_t operator()(const SpotKey& k) const noexcept
            {
                std::size_t h = std::hash<RE::FormID>{}(k.spaceID);
                h ^= std::hash<std::int32_t>{}(k.gx) + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
                h ^= std::hash<std::int32_t>{}(k.gy) + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
                return h;
            }
        };

        static SpotKey MakeSpotKey(RE::FormID spaceID, const RE::NiPoint3& pos) noexcept;

        bool IsSpotAllowed(
            RE::TESObjectCELL* cell,
            const RE::NiPoint3& markerPos,
            const RE::NiPoint3& surfacePt,
            MarkerKind kind,
            // Which way the pose faces, and the reference it rests on - both needed
            // to ask whether an object is in the way, since the zones are measured
            // in the marker's own axes and the support itself is not an obstacle.
            float yaw,
            RE::FormID supportRefID,
            const SettingsData& cfg,
            const char*& outReason,
            // Optional: the filter's own words, where it has any worth reading.
            std::string* outDetail = nullptr);

        // The one test both the automatic scanner and the presets go through. topZ
        // is the height of the surface under the hands or the seat, relative to the
        // marker's own position.
        struct Blocker
        {
            RE::FormID  refID{ 0 };
            std::string name;
            std::string zone;
        };

        bool IsSpotClear(
            RE::TESObjectCELL* cell,
            const RE::NiPoint3& markerPos,
            float yaw,
            float topZ,
            MarkerKind kind,
            RE::FormID supportRefID,
            Blocker* outBlocker = nullptr);

        bool SpawnMarker(RE::TESObjectCELL* cell, const CandidateSpot& spot, const SettingsData& cfg);
        void Tick(float dtSec, const SettingsData& cfg);
        void ClearAutoMarkers(bool releaseOccupants);
        void ClearAutoMarkersInCell(RE::FormID cellID, bool releaseOccupants);

        // Drops an auto marker from bookkeeping while leaving its reference alive, so
        // SpawnOrAdoptPresetMarker can take that same reference over as a preset.
        // Without this the ref would be tracked twice, once as auto and once as preset.
        bool DetachAutoMarker(RE::FormID refID);
        void ClearPresetMarkers(bool releaseOccupants);
        void ClearAll(bool releaseOccupants);
        void OnCellDetached(RE::FormID cellID);

        // Preset marker lifecycle (never evicted by auto-scanner, not stored in 'MRKS').
        static bool IsMarkerRefReady(const RE::TESObjectREFR* ref) noexcept;
        bool        IsOurBaseForm(const RE::TESBoundObject* base) const noexcept;
        RE::FormID  SpawnOrAdoptPresetMarker(
            RE::TESObjectCELL* cell,
            const std::string& presetId,
            MarkerKind kind,
            const RE::NiPoint3& pos,
            float yawRad,
            float floorZ,
            RE::FormID existingRefID = 0);
        RE::FormID UpdatePresetMarkerPose(
            const std::string& presetId,
            RE::TESObjectCELL* cell,
            MarkerKind kind,
            const RE::NiPoint3& pos,
            float yawRad,
            float floorZ);
        void RemovePresetMarker(const std::string& presetId, bool releaseOccupant = true);
        bool HasPresetMarkersInCell(RE::FormID cellID) const noexcept;
        int  CountAutoInCell(RE::FormID cellID) const noexcept;
        int  CountPresetInCell(RE::FormID cellID) const noexcept;
        std::optional<ActiveMarker> FindMarkerByPresetId(const std::string& presetId) const;
        std::optional<ActiveMarker> FindMarkerByRefId(RE::FormID refID) const;
        std::vector<ActiveMarker>   GetAutoMarkersInCell(RE::FormID cellID) const;
        RE::TESFurniture*           GetBaseFormForKind(MarkerKind kind) const noexcept;

        // Serialization (zero-save-bloat tracking of dynamic marker FormIDs)
        void OnSave(SKSE::SerializationInterface* intfc);
        void OnLoad(SKSE::SerializationInterface* intfc, std::uint32_t version, std::uint32_t length);
        void OnRevert();
        void OnPostLoadGame();

        // Director & UI helpers
        std::vector<ActiveMarker> FindFreeMarkersInReach(
            RE::FormID spaceID,
            const RE::NiPoint3& npcPos,
            float maxDist,
            float maxDz,
            std::size_t maxResults = 4) const;
        RE::NiPointer<RE::TESObjectREFR> ResolveMarkerRef(RE::FormID refID) const;
        bool ReserveMarker(
            RE::FormID refID,
            RE::ObjectRefHandle npc,
            RE::FormID npcFormID,
            std::string_view npcName,
            std::uint64_t durationMs);
        void ReleaseReservation(RE::FormID refID, RE::FormID npcFormID = 0);
        void MarkUsed(RE::FormID refID);
        bool IsOurMarker(RE::FormID refID) const;
        std::uint64_t GetGeneration() const noexcept { return generation_; }
        // How many small statics are being treated as objects. Reported so a live
        // test can tell this rule's effect on the counts from everything else's.
        int GetSmallStaticObstacleCount() const noexcept;

        std::vector<ActiveMarker> GetSnapshot() const;

    private:
        struct CellCache
        {
            std::vector<RE::NiPoint3> vanillaMarkers;
            std::vector<RE::NiPoint3> doors;
            std::vector<RE::NiPoint3> fires;

            // A stream or pond placed as objects rather than as the cell's water
            // height: cell->GetWaterHeight() knows nothing about those, which is
            // how markers ended up standing in the Whiterun brook.
            struct WaterVolume
            {
                RE::NiPoint3 centre{};
                float        halfX{ 64.0f };
                float        halfY{ 64.0f };
                float        topZ{ 0.0f };
            };
            std::vector<WaterVolume>  waters;
            // Objects near a pose, as boxes rather than points. A point was the old
            // rule and it got the tavern wrong both ways: a wide wheel of cheese 39
            // units out was ignored while a small goblet 21 units out blocked a spot.
            struct Obstacle
            {
                RE::NiPoint3  centre{};
                float         halfX{ 0.0f };
                float         halfY{ 0.0f };
                float         halfZ{ 0.0f };
                float         yaw{ 0.0f };
                RE::FormID    refID{ 0 };
                std::string   name;
                bool          smallStatic{ false };
            };
            std::vector<Obstacle>     obstacles;
            bool                      refsScanned{ false };
            // When the objects were last read. Things get picked up, dropped and
            // moved, and a cache built once on cell load never notices.
            std::uint64_t             refsScannedMs{ 0 };
            bool                      anchorsQueued{ false };
        };

        MarkerManager() = default;

        bool TryMakeRoomForSpot(
            RE::TESObjectCELL* targetCell,
            const RE::NiPoint3& playerPos,
            const RE::NiPoint3& spotPos,
            const SettingsData& cfg);
        void RebuildIndex();
        // Rebuilds the spatial index when markers_ has changed since it was built.
        // Keyed on generation_, which every markers_ mutation bumps, so the index
        // cannot silently go stale however a marker was added, removed or moved.
        void EnsureSpatialIndex() const;
        void PublishSnapshotCache();
        void DestroyRef(RE::FormID refID, bool releaseOccupant, RE::ObjectRefHandle handle = {});
        void RefreshOccupancy(const SettingsData& cfg);
        void EvictFarOrOld(const RE::NiPoint3& playerPos, const SettingsData& cfg);
        // Markers near the player are asked again whether their space is still
        // free, a few per tick, so a tankard put down or picked up is noticed.
        void RecheckClearanceNearPlayer(const RE::NiPoint3& playerPos, const SettingsData& cfg);
        // Re-reads just the objects of one cell. Kept apart from EnsureCellCache so a
        // refresh cannot duplicate the doors, fires and water it also collects.
        void RefreshObstacles(RE::TESObjectCELL* cell, CellCache& cache);
        bool AppendObstacle(
            RE::TESObjectREFR* ref, RE::TESBoundObject* base, std::uint8_t formType, CellCache& cache);

        RE::TESFurniture* sitBase_{ nullptr };
        RE::TESFurniture* wallBase_{ nullptr };
        RE::TESFurniture* railBase_{ nullptr };

        std::vector<ActiveMarker>                    markers_;
        std::unordered_map<RE::FormID, std::size_t>  idToIndex_;
        std::unordered_map<std::string, std::size_t> presetIdToIndex_;
        std::unordered_map<RE::FormID, int>          cellAutoCounts_;
        std::unordered_map<RE::FormID, int>          cellPresetCounts_;
        int                                          autoMarkerCount_{ 0 };
        bool                                         loggedFirstSpawn3D_{ false };
        std::unordered_map<RE::FormID, CellCache>    cellCaches_;
        std::vector<RE::FormID>                      pendingLoadIds_;
        // Scratch for RefreshOccupancy: reused so the 0.75 s pass allocates nothing.
        std::vector<RE::FormID>                      prevOccupantIds_;

        mutable std::unordered_map<SpotKey, std::vector<std::size_t>, SpotKeyHash> spatialIndex_;
        mutable std::uint64_t                        spatialGen_{ 0 };
        std::uint64_t                                generation_{ 1 };
        float                                        maintenanceTimer_{ 0.0f };

        mutable std::mutex                           snapshotMutex_;
        std::vector<ActiveMarker>                    snapshotCache_;
    };
}
