#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace DynamicSitAndLean
{
    enum class MarkerKind : std::uint8_t
    {
        kSit = 0,
        kWallLean = 1,
        kRailLean = 2
    };

    enum class PlacementMode : int
    {
        kHybrid = 0,      // Presets + auto-generation
        kAutoOnly = 1,    // Procedural scanning only
        kManualOnly = 2   // Presets only (no auto-scan)
    };

    enum class DirectorMode : int
    {
        kNativeSandboxOnly = 0,
        kHybridDirector = 1
    };

    enum class Language : int
    {
        kEnglish = 0,
        kRussian = 1
    };

    // Bumped whenever a default changes in a way an existing INI should pick up.
    // 1 = no version key (anything written before 1.3.3).
    // 2 = fDirectorReach default raised 260 -> 400.
    // 3 = fDirectorReach default raised 400 -> 900.
    // 4 = fNpcIdleDelaySec default lowered 6 -> 3.
    inline constexpr int kSettingsFormatVersion = 4;

    struct SettingsData
    {
        // Version of the INI this came from, so Load() can migrate stale defaults
        // once instead of overriding a value the user chose on purpose.
        int          formatVersion{ kSettingsFormatVersion };
        // [General]
        bool         enabled{ true };
        bool         enableSit{ true };
        bool         enableWallLean{ true };
        bool         enableRailLean{ true };
        bool         allowTreeLean{ true };
        Language     language{ Language::kRussian };
        int          maxActiveMarkers{ 64 };
        int          maxMarkersPerCell{ 36 };
        float        scanRadius{ 1600.0f };
        float        despawnRadius{ 2800.0f };
        int          rayBudgetPerFrame{ 24 };
        float        scanCooldownSec{ 0.25f };
        bool         debugLog{ false };

        // [Geometry]
        float        minSitHeight{ 22.0f };
        float        maxSitHeight{ 48.0f };
        float        seatZOffset{ 0.0f };
        float        seatEdgeInset{ 16.0f };
        float        maxSeatSlopeDeg{ 14.0f };
        float        minHeadroom{ 88.0f };
        float        wallStandOffset{ 18.0f };
        float        railStandOffset{ 26.0f };
        float        minRailHeight{ 46.0f };
        float        maxRailHeight{ 74.0f };
        float        maxWallTiltDeg{ 12.0f };
        float        minPassageClearance{ 95.0f };

        // [Filters]
        float        minMarkerSpacing{ 95.0f };
        float        minVanillaMarkerDist{ 85.0f };
        float        minDoorDist{ 115.0f };
        // Keep-away radius from burning things. The hazard test used to look only
        // at the object the validating ray hit, so a bench next to a lit brazier
        // passed: the brazier is a different reference and nothing measured it.
        float        minFireDist{ 140.0f };
        bool         requireNavMesh{ true };
        float        maxNavMeshDist{ 64.0f };
        bool         allowInteriors{ true };
        bool         allowExteriors{ true };

        // [Director]
        DirectorMode directorMode{ DirectorMode::kHybridDirector };
        // 3, not 6: measured in a village, residents stood for up to 5.5 s and then
        // moved on, so a 6 s threshold was almost never reached.
        float        npcIdleDelaySec{ 3.0f };
        // 900, not 400: measured in a village, the nearest free marker for a
        // standing resident was 235, 616, 673, 1846 and 2254 units away, so at 400
        // almost nobody reached one. The NPC walks there by navmesh anyway.
        float        directorReach{ 900.0f };
        float        directorChance{ 0.65f };
        int          maxDirectedNPCs{ 6 };
        float        npcCooldownSec{ 45.0f };
        float        maxStayDurationSec{ 75.0f };
        bool         allowFollowers{ true };
        bool         allowGuards{ true };

        // [Editor]
        PlacementMode placementMode{ PlacementMode::kHybrid };
        std::string   editorHotkey{ "F8" };
        bool          editorFreeLook{ true };
        float         editorReach{ 1200.0f };
        bool          editorAutoAlign{ true };
        bool          editorSnap{ false };
        float         editorGridStep{ 16.0f };
        float         editorRotStepDeg{ 15.0f };

        // [Debug]
        bool         debugDraw{ false };
        bool         debugShowSit{ true };
        bool         debugShowWall{ true };
        bool         debugShowRail{ true };
        bool         debugShowLabels{ true };
        bool         debugShowArrows{ true };
        bool         debugShowRejected{ false };
        float        debugMaxDistance{ 1800.0f };
    };

    // Pure helpers (unit-testable without Skyrim headers)
    enum class PackageClass : std::uint8_t
    {
        kUnsafe = 0,
        kSandbox = 1,
        kGuard = 2,
        kFollow = 3
    };

    void         ClampSettings(SettingsData& d) noexcept;
    SettingsData ParseIniText(std::string_view text, const SettingsData& base = {});

    // Raises defaults an older INI predates. Returns true when something changed,
    // so the caller knows to write the file back and stop migrating next time.
    bool         MigrateSettings(SettingsData& d) noexcept;
    std::string  SerializeIniText(const SettingsData& d);
    bool         IsBlacklistedName(std::string_view text) noexcept;

    // A burning thing one should not sit beside. Narrower than IsBlacklistedName
    // on purpose: that list also holds furniture words ("chair", "bench") and
    // small lights, which must not create a 140-unit exclusion zone each.
    bool         IsFireHazardName(std::string_view text) noexcept;

    // Bulky objects that are never a railing: barrels, crates, chests, dressers.
    // A rail is a long narrow top edge; these only look like one to a ray that
    // hits their side and finds empty space behind them.
    bool         IsBulkyObjectName(std::string_view text) noexcept;

    // A water surface placed as an object. cell->GetWaterHeight() only knows the
    // cell's own water level, so a stream built from statics is invisible to it.
    bool         IsWaterName(std::string_view text) noexcept;

    // A seat with something lying on it. Two halves, both testable:
    //  - the object type: loose gear, tools and crockery count as clutter, the
    //    world itself (terrain, buildings, trees) does not;
    //  - the seat itself: a smith's workbench has its press modelled into the nif,
    //    so no separate reference exists to find and the model has to be named.
    bool         IsClutterFormType(std::uint8_t formType) noexcept;

    // Things that are not loose clutter but still occupy the space a pose needs: a
    // sack (CONT 28), a chair (FURN 40), a plant (FLOR 39) or an activator with a
    // body (ACTI 24). A live report found a large sack right in front of a wall
    // lean, and nothing looked at it because it is none of the types above.
    bool         IsBodyBlockingFormType(std::uint8_t formType) noexcept;

    // A wall lean needs a solid piece of architecture or a tree trunk, not a
    // container door (wardrobe, barrel stack), an interactive activator (weapon
    // rack), furniture or a movable prop.
    bool         IsWallUnsuitableFormType(std::uint8_t formType) noexcept;

    // Small flora (TREE 38) placed inside planters or beds (lavender, ferns,
    // cotton): NPCs should not sit inside them, while large outdoor trees stay
    // out of the clutter box list.
    bool         IsSmallFloraObstacle(float extentX, float extentY, float extentZ) noexcept;

    // A ladder, a post or a pole: something tall whose footprint is too narrow in one
    // direction to sit on. Shape, not a list of names, so it also covers the ladders
    // and poles of mods. A stair walkway, a barrel, a crate or a chair is never thin
    // in both senses; a low narrow ledge stays allowed, because it is not tall.
    bool         IsThinTallSupport(float extentX, float extentY, float extentZ) noexcept;

    // A static small enough to be a thing rather than a piece of the building. A mod
    // placed shields and weapons around a crate as plain statics, and nothing saw
    // them. Walls, floors and trims are long in at least one direction, so size is
    // what tells them apart.
    bool         IsSmallStatic(float extentX, float extentY, float extentZ) noexcept;

    // A seat hanging on the side edge of the top tread of a steep open stair. Both
    // earlier rules pass it: the stair is not thin and tall, and there is a landing
    // behind it. Measured in a live test against eighteen good seats, three things
    // tell it apart, and all of them are heights from rays cast downward.
    //
    // Everything is relative to the marker's own z. A sample that hit nothing should
    // be passed as kNoSurface.
    inline constexpr float kNoSurface = -10000.0f;

    struct SeatFooting
    {
        float floorLeft{ 0.0f };   // fwd 36, side -20
        float floorRight{ 0.0f };  // fwd 36, side +20
        float seatLeft{ 0.0f };    // fwd 8, side -12
        float seatRight{ 0.0f };   // fwd 8, side +12
        float seatCentre{ 0.0f };  // the seat the rays already found
        float floorNear{ 0.0f };   // fwd 36
        float floorFar{ 0.0f };    // fwd 96
    };

    // Returns the reason it is not a seat, or nullptr when it is one.
    const char*  SeatFootingFault(const SeatFooting& f) noexcept;
    bool         IsClutteredSeatModel(std::string_view text) noexcept;

    // Not something to rest your hands on: a loose heap rather than a rail or a
    // ledge. A live test found a rail leaning on a pile of firewood logs.
    bool         IsPoorHandrailModel(std::string_view text) noexcept;

    // Form types that must never become a RAIL lean surface. Takes the raw
    // RE::FormType value so it stays unit-testable without Skyrim headers.
    bool         IsRailUnsuitableFormType(std::uint8_t formType) noexcept;
    PackageClass ClassifyPackageTemplate(std::uint32_t templateFormID, std::string_view templateEditorID) noexcept;

    // What an actor is actually doing, read from PACKAGE_PROCEDURE_TYPE. Needed
    // because a package with no template parent used to be denied outright, and
    // that is most packages in a modded load order: in a live test 774 of 796
    // actors were skipped for exactly that reason and nobody ever sat down.
    // Takes the raw enum value so it stays testable without Skyrim headers.
    PackageClass ClassifyPackageProcedure(std::int32_t procedureType) noexcept;

    // How long an actor has been standing about. The first version anchored the
    // position on the first sighting and never moved the anchor while the actor
    // counted as still, so a slow drift - a sweeping or shuffling NPC - crossed
    // the threshold after a few seconds and wiped the counter every time. In a
    // live test five NPCs stood for over 30 s and never once "stood still" for 6.
    // Measuring the step between ticks instead separates standing from walking:
    // a walk covers tens of units per tick, an idle animation a few.
    float AccumulateIdle(float idleSec, float stepDist, float tickSec,
                         float stepThreshold) noexcept;

    // How long a directed walk may take. A flat 16 s came from when the director's
    // reach was 400 units; at a walk an NPC covers roughly 60 units a second, so a
    // 900-unit walk was cut off long before arrival. The ceiling is there so a
    // stuck actor still hands the marker back.
    std::uint64_t WalkTimeoutForDistance(float dist2D) noexcept;
    std::optional<std::uint32_t> ParseDirectInputKeySpec(std::string_view spec) noexcept;
    std::string                  FormatDirectInputKeyCode(std::uint32_t code);
    std::uint32_t                ResolveEditorHotkeyCode(std::string_view spec) noexcept;

    // True when the two settings differ in any parameter that changes what a tile
    // scan would find, so already-scanned tiles have to be probed again.
    [[nodiscard]] bool ScanParamsDiffer(const SettingsData& a, const SettingsData& b) noexcept;

    class Settings
    {
    public:
        static Settings& Get();

        SettingsData GetSnapshot() const;
        void         Apply(const SettingsData& data);
        bool         Load();
        bool         Save(const SettingsData& data);

        // Set by Apply()/Load()/Save() when the new settings invalidate scanned tiles; the
        // scanner consumes it once and rescans. Without this, geometry edits
        // applied at runtime only affected tiles nobody had probed yet.
        [[nodiscard]] bool ConsumeScanDirty() noexcept;

        // Monotonically incremented whenever Settings changes via Apply()/Load()/Save().
        [[nodiscard]] std::uint64_t GetVersion() const noexcept { return version_.load(std::memory_order_acquire); }

    private:
        Settings() = default;

        mutable std::mutex         mutex_;
        SettingsData               data_{};
        bool                       scanDirty_{ false };
        std::atomic<std::uint64_t> version_{ 1 };
    };
}
