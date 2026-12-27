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

    struct SettingsData
    {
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
        bool         requireNavMesh{ true };
        float        maxNavMeshDist{ 64.0f };
        bool         allowInteriors{ true };
        bool         allowExteriors{ true };

        // [Director]
        DirectorMode directorMode{ DirectorMode::kHybridDirector };
        float        npcIdleDelaySec{ 6.0f };
        float        directorReach{ 400.0f };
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
    std::string  SerializeIniText(const SettingsData& d);
    bool         IsBlacklistedName(std::string_view text) noexcept;
    PackageClass ClassifyPackageTemplate(std::uint32_t templateFormID, std::string_view templateEditorID) noexcept;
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
