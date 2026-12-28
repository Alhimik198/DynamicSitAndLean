#include "Core/MathUtils.h"
#include "World/WaterQuery.h"
#include "Core/Settings.h"
#include "World/NavMeshValidator.h"
#include "World/PresetData.h"
#include "World/SpotClearance.h"
#include "Core/TextUtils.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

namespace
{
    int g_failures = 0;

    void Check(bool cond, const char* msg)
    {
        if (!cond) {
            std::fprintf(stderr, "[FAIL] %s\n", msg);
            ++g_failures;
        }
    }

    bool Near(float a, float b, float eps = 1e-4f)
    {
        return std::fabs(a - b) <= eps;
    }

    void TestMathYawRoundTrip()
    {
        using namespace DynamicSitAndLean::Math;
        const Vec3 dirs[] = {
            {  0.0f,  1.0f, 0.0f },
            {  1.0f,  0.0f, 0.0f },
            {  0.0f, -1.0f, 0.0f },
            { -1.0f,  0.0f, 0.0f },
            {  0.70710678f,  0.70710678f, 0.0f },
            { -0.70710678f,  0.70710678f, 0.0f },
            {  0.70710678f, -0.70710678f, 0.0f },
            { -0.70710678f, -0.70710678f, 0.0f },
        };
        for (const auto& d : dirs) {
            const float yaw = HeadingYawFromDir(d.x, d.y);
            const Vec3 fwd = ForwardFromYaw(yaw);
            Check(Near(fwd.x, d.x, 1e-3f) && Near(fwd.y, d.y, 1e-3f), "Yaw/Forward round-trip mismatch");
        }
        Check(Near(SitMarkerZ(134.0f, 0.0f), 100.0f), "SitMarkerZ default offset must subtract 34");
        Check(Near(SitMarkerZ(134.0f, 2.5f), 102.5f), "SitMarkerZ custom offset mismatch");
        Check(Near(SitSeatZFromMarkerZ(SitMarkerZ(134.0f, 0.0f)), 134.0f), "SitSeatZFromMarkerZ round-trip");
        Check(Near(SitSeatZFromMarkerZ(100.0f), 134.0f), "SitSeatZFromMarkerZ must add 34");
        Check(Near(AngleDegBetween({ 0, 0, 1 }, { 1, 0, 0 }), 90.0f, 1e-3f), "AngleDegBetween orthogonal");
        Check(Near(AngleDegBetween({ 0, 0, 1 }, { 0, 0, 1 }), 0.0f, 1e-3f), "AngleDegBetween parallel");
    }

    void TestBlacklist()
    {
        using DynamicSitAndLean::IsBlacklistedName;
        // Must reject hazards, doors, and vanilla furniture
        Check(IsBlacklistedName("ImpBrazier01"), "brazier should be blacklisted");
        Check(IsBlacklistedName("Campfire01Burning"), "campfire should be blacklisted");
        Check(IsBlacklistedName("BlacksmithForge01"), "forge should be blacklisted");
        Check(IsBlacklistedName("WRDoor01"), "door should be blacklisted");
        Check(IsBlacklistedName("CommonChair01"), "chair should be blacklisted");
        Check(IsBlacklistedName("WoodBench02"), "bench should be blacklisted");
        Check(IsBlacklistedName("FarmBed01"), "bed should be blacklisted");
        Check(IsBlacklistedName("TrapSpikeFloor"), "trap/spike should be blacklisted");
        Check(IsBlacklistedName("AlchemyWorkbench"), "workbench/alchemy should be blacklisted");

        // Must allow crates, walls, rocks, barrels, pillars, ruins
        Check(!IsBlacklistedName("CrateSmall01"), "crate should be allowed");
        Check(!IsBlacklistedName("Barrel02"), "barrel should be allowed");
        Check(!IsBlacklistedName("WRWallStone01"), "wall should be allowed");
        Check(!IsBlacklistedName("RockCliff04"), "rock should be allowed");
        Check(!IsBlacklistedName("NordicPillar01"), "pillar should be allowed");
        Check(!IsBlacklistedName("FarmStoneLowWall"), "low stone wall should be allowed");
    }

    void TestScanParamsDiffer()
    {
        using namespace DynamicSitAndLean;
        const SettingsData base{};

        SettingsData same = base;
        Check(!ScanParamsDiffer(base, same), "identical settings must not force a rescan");

        // Cosmetic and behavioural knobs must not throw away scanned tiles.
        SettingsData cosmetic = base;
        cosmetic.debugDraw = !base.debugDraw;
        cosmetic.debugShowLabels = !base.debugShowLabels;
        cosmetic.language = Language::kEnglish;
        cosmetic.maxActiveMarkers = base.maxActiveMarkers + 1;
        cosmetic.rayBudgetPerFrame = base.rayBudgetPerFrame + 1;
        cosmetic.directorChance = 0.1f;
        cosmetic.editorGridStep = 32.0f;
        Check(!ScanParamsDiffer(base, cosmetic),
              "cosmetic/director/editor changes must not force a rescan");

        // Anything that changes what a probe would accept must force one.
        SettingsData geom = base;
        geom.minSitHeight = base.minSitHeight + 1.0f;
        Check(ScanParamsDiffer(base, geom), "sit height change must force a rescan");

        SettingsData filt = base;
        filt.requireNavMesh = !base.requireNavMesh;
        Check(ScanParamsDiffer(base, filt), "navmesh requirement change must force a rescan");

        SettingsData radius = base;
        radius.scanRadius = base.scanRadius + 128.0f;
        Check(ScanParamsDiffer(base, radius), "scan radius change must force a rescan");

        SettingsData kinds = base;
        kinds.enableRailLean = !base.enableRailLean;
        Check(ScanParamsDiffer(base, kinds), "toggling a marker kind must force a rescan");

        SettingsData place = base;
        place.allowExteriors = !base.allowExteriors;
        Check(ScanParamsDiffer(base, place), "exterior toggle must force a rescan");
    }

    // The marker spacing index only works if a grid query can never miss a marker
    // that the old linear scan would have found. That reduces to one invariant:
    // two points within `radius` of each other are at most GridRingFor cells apart
    // on each axis. Checked here against the real clamp range of fMinMarkerSpacing.
    void TestGridNeighbourhoodCoversRadius()
    {
        using namespace DynamicSitAndLean::Math;
        constexpr float kCell = 320.0f;  // MarkerManager::kSpotGridSize

        Check(GridIndex(0.0f, kCell) == 0, "origin is in cell 0");
        Check(GridIndex(319.0f, kCell) == 0, "just below the cell size stays in cell 0");
        Check(GridIndex(320.0f, kCell) == 1, "the cell size starts the next cell");
        Check(GridIndex(-1.0f, kCell) == -1, "negative coordinates floor downwards");
        Check(GridIndex(-320.0f, kCell) == -1, "negative boundary floors downwards");
        Check(GridRingFor(0.0f, kCell) == 0, "a zero radius needs no neighbours");
        Check(GridRingFor(320.0f, kCell) == 1, "exactly one cell of radius needs one ring");
        Check(GridRingFor(321.0f, kCell) == 2, "just over one cell needs two rings");
        Check(GridRingFor(100.0f, 0.0f) == 0, "a zero cell size must not divide by zero");

        // Walk the clamp range of fMinMarkerSpacing over a deterministic spread of
        // coordinates, including negatives and exact cell boundaries.
        int checked = 0;
        for (float radius = 40.0f; radius <= 300.0f; radius += 10.0f) {
            const int ring = GridRingFor(radius, kCell);
            Check(ring >= 1, "any in-range spacing needs at least one ring");
            for (int step = -40; step <= 40; ++step) {
                const float a = static_cast<float>(step) * 37.5f;
                for (float delta : { -radius, -radius * 0.5f, -1.0f, 0.0f,
                                     1.0f, radius * 0.5f, radius }) {
                    const float b = a + delta;
                    const int ia = GridIndex(a, kCell);
                    const int ib = GridIndex(b, kCell);
                    const int gap = (ia > ib) ? (ia - ib) : (ib - ia);
                    Check(gap <= ring,
                          "points within the radius must stay inside the visited rings");
                    ++checked;
                }
            }
        }
        Check(checked > 5000, "the invariant sweep should cover a wide spread");
    }

    void TestSettingsRoundTripAndClamp()
    {
        using namespace DynamicSitAndLean;
        SettingsData orig{};
        orig.enabled = true;
        orig.enableSit = true;
        orig.enableWallLean = false;
        orig.enableRailLean = true;
        orig.allowTreeLean = false;
        orig.language = Language::kEnglish;
        orig.maxActiveMarkers = 96;
        orig.maxMarkersPerCell = 48;
        orig.scanRadius = 2100.0f;
        orig.despawnRadius = 3500.0f;
        orig.rayBudgetPerFrame = 32;
        orig.scanCooldownSec = 0.50f;
        orig.minSitHeight = 25.0f;
        orig.maxSitHeight = 52.0f;
        orig.seatZOffset = -1.5f;
        orig.minMarkerSpacing = 120.0f;
        orig.minDoorDist = 140.0f;
        orig.requireNavMesh = false;
        orig.maxNavMeshDist = 92.0f;
        orig.directorMode = DirectorMode::kNativeSandboxOnly;
        orig.directorChance = 0.42f;
        orig.debugDraw = true;
        orig.debugShowRejected = true;
        orig.debugMaxDistance = 2400.0f;

        const std::string ini = SerializeIniText(orig);
        const SettingsData parsed = ParseIniText(ini);

        Check(parsed.enableWallLean == false, "enableWallLean round-trip");
        Check(parsed.allowTreeLean == false, "allowTreeLean round-trip");
        Check(parsed.language == Language::kEnglish, "language round-trip");
        Check(parsed.maxActiveMarkers == 96, "maxActiveMarkers round-trip");
        Check(parsed.maxMarkersPerCell == 48, "maxMarkersPerCell round-trip");
        Check(Near(parsed.scanRadius, 2100.0f, 0.2f), "scanRadius round-trip");
        Check(Near(parsed.despawnRadius, 3500.0f, 0.2f), "despawnRadius round-trip");
        Check(Near(parsed.seatZOffset, -1.5f, 0.05f), "seatZOffset round-trip");
        Check(Near(parsed.minDoorDist, 140.0f, 0.2f), "minDoorDist round-trip");
        Check(parsed.requireNavMesh == false, "requireNavMesh round-trip");
        Check(Near(parsed.maxNavMeshDist, 92.0f, 0.2f), "maxNavMeshDist round-trip");
        Check(parsed.directorMode == DirectorMode::kNativeSandboxOnly, "directorMode round-trip");
        Check(Near(parsed.directorChance, 0.42f, 0.01f), "directorChance round-trip");
        Check(parsed.debugDraw == true, "debugDraw round-trip");
        Check(parsed.debugShowRejected == true, "debugShowRejected round-trip");

        // Clamp bounds check + inline comment stripping + BOM tolerance
        const char* dirtyIni =
            "\xEF\xBB\xBF[General]\n"
            "iMaxActiveMarkers = 9999 ; clamped\n"
            "iMaxMarkersPerCell = 9999\n"
            "fScanRadius = 50\n"
            "fDespawnRadius = 10\n"
            "[Geometry]\n"
            "fMinSitHeight = 50\n"
            "fMaxSitHeight = 20\n"
            "[Director]\n"
            "fDirectorChance = 5.0\n"
            "[Filters]\n"
            "fMaxNavMeshDist = 999\n";
        const SettingsData clamped = ParseIniText(dirtyIni);
        Check(clamped.maxActiveMarkers == 256, "maxActiveMarkers upper clamp");
        Check(clamped.maxMarkersPerCell <= clamped.maxActiveMarkers, "maxMarkersPerCell <= maxActiveMarkers");
        Check(clamped.scanRadius >= 300.0f, "scanRadius lower clamp");
        Check(clamped.despawnRadius >= clamped.scanRadius + 200.0f, "despawnRadius > scanRadius");
        Check(clamped.maxSitHeight >= clamped.minSitHeight + 4.0f, "maxSitHeight > minSitHeight");
        Check(Near(clamped.maxNavMeshDist, 200.0f), "maxNavMeshDist upper clamp");
        Check(Near(clamped.directorChance, 1.0f), "directorChance upper clamp");

        const SettingsData lowNav = ParseIniText("[Filters]\nfMaxNavMeshDist = 2\n");
        Check(Near(lowNav.maxNavMeshDist, 16.0f), "maxNavMeshDist lower clamp");
    }

    void TestNavMeshGeometryAndGrid()
    {
        using namespace DynamicSitAndLean;
        using namespace DynamicSitAndLean::Math;

        // Sloped triangle: z = 10 + 0.1 * x
        const Vec3 a{ 0.0f, 0.0f, 10.0f };
        const Vec3 b{ 100.0f, 0.0f, 20.0f };
        const Vec3 c{ 0.0f, 100.0f, 10.0f };

        // Strictly inside
        const Vec3 inPt = ClosestPointOnTriangle2D(20.0f, 30.0f, a, b, c);
        Check(Near(inPt.x, 20.0f) && Near(inPt.y, 30.0f) && Near(inPt.z, 12.0f, 1e-3f), "ClosestPoint interior sloped Z");

        // Outside edge (a-b): orthogonal foot at (40, 0, 14)
        const Vec3 edgePt = ClosestPointOnTriangle2D(40.0f, -25.0f, a, b, c);
        Check(Near(edgePt.x, 40.0f) && Near(edgePt.y, 0.0f) && Near(edgePt.z, 14.0f, 1e-3f), "ClosestPoint edge foot");

        // Outside vertex (b)
        const Vec3 vertPt = ClosestPointOnTriangle2D(130.0f, -20.0f, a, b, c);
        Check(Near(vertPt.x, 100.0f) && Near(vertPt.y, 0.0f) && Near(vertPt.z, 20.0f, 1e-3f), "ClosestPoint vertex clamp");

        // Degenerate collinear triangle fallback
        const Vec3 degPt = ClosestPointOnTriangle2D(50.0f, 10.0f, { 0, 0, 0 }, { 50, 0, 5 }, { 100, 0, 10 });
        Check(Near(degPt.x, 50.0f) && Near(degPt.y, 0.0f) && Near(degPt.z, 5.0f, 1e-3f), "ClosestPoint degenerate fallback");

        // Spatial grid queries including multi-story disambiguation
        NavMeshSpatialGrid grid;
        grid.AddTriangle({ 0, 0, 0 }, { 200, 0, 0 }, { 0, 200, 0 });
        grid.AddTriangle({ 200, 0, 0 }, { 200, 200, 0 }, { 0, 200, 0 });
        // Second floor directly above at z = 180
        grid.AddTriangle({ 0, 0, 180 }, { 200, 0, 180 }, { 0, 200, 180 });
        grid.AddTriangle({ 200, 0, 180 }, { 200, 200, 180 }, { 0, 200, 180 });

        Vec3 hit{};
        float dist = 0.0f;
        Check(grid.QueryNearest({ 50, 50, 0 }, 0.0f, 64.0f, 42.0f, hit, dist) && Near(dist, 0.0f) && Near(hit.z, 0.0f),
            "NavMesh grid direct ground-floor hit");
        Check(grid.QueryNearest({ 50, 50, 180 }, 180.0f, 64.0f, 42.0f, hit, dist) && Near(dist, 0.0f) && Near(hit.z, 180.0f),
            "NavMesh grid direct second-floor hit");
        Check(grid.QueryNearest({ -30, 50, 0 }, 0.0f, 64.0f, 42.0f, hit, dist) && Near(dist, 30.0f, 1e-2f) && Near(hit.x, 0.0f),
            "NavMesh grid edge hit within radius");
        Check(!grid.QueryNearest({ -80, 50, 0 }, 0.0f, 64.0f, 42.0f, hit, dist),
            "NavMesh grid horizontal miss");
        Check(!grid.QueryNearest({ 50, 50, 90 }, 90.0f, 64.0f, 42.0f, hit, dist),
            "NavMesh grid vertical Z gap miss");

        // Exterior 4096-unit cell overlap checks
        Check(DoesRangeOverlapExteriorCell(2000.0f, 2000.0f, 115.0f, 0, 0), "cell (0,0) interior");
        Check(!DoesRangeOverlapExteriorCell(2000.0f, 2000.0f, 115.0f, 1, 0), "cell (1,0) far from interior");
        Check(DoesRangeOverlapExteriorCell(4050.0f, 2000.0f, 115.0f, 0, 0), "border X overlaps (0,0)");
        Check(DoesRangeOverlapExteriorCell(4050.0f, 2000.0f, 115.0f, 1, 0), "border X overlaps (1,0)");
        Check(DoesRangeOverlapExteriorCell(4080.0f, 4080.0f, 115.0f, 0, 0) &&
              DoesRangeOverlapExteriorCell(4080.0f, 4080.0f, 115.0f, 1, 0) &&
              DoesRangeOverlapExteriorCell(4080.0f, 4080.0f, 115.0f, 0, 1) &&
              DoesRangeOverlapExteriorCell(4080.0f, 4080.0f, 115.0f, 1, 1),
              "corner overlaps all 4 cells");
        Check(DoesRangeOverlapExteriorCell(50.0f, 50.0f, 115.0f, -1, -1), "negative cell (-1,-1) near origin");
    }

    void TestPackageTemplateClassifier()
    {
        using DynamicSitAndLean::ClassifyPackageTemplate;
        using DynamicSitAndLean::PackageClass;

        // Vanilla Skyrim.esm templates
        Check(ClassifyPackageTemplate(0x0001C254, "Sandbox") == PackageClass::kSandbox, "vanilla Sandbox");
        Check(ClassifyPackageTemplate(0x000604EE, "SandboxWorking") == PackageClass::kSandbox, "vanilla SandboxWorking");
        Check(ClassifyPackageTemplate(0x00068B86, "SandboxMultiLocation") == PackageClass::kSandbox, "vanilla SandboxMultiLocation");
        Check(ClassifyPackageTemplate(0x000654E2, "DoNothing") == PackageClass::kSandbox, "vanilla DoNothing");
        Check(ClassifyPackageTemplate(0x000503D0, "HoldPosition") == PackageClass::kSandbox, "vanilla HoldPosition");

        Check(ClassifyPackageTemplate(0x0001C9FF, "GuardPost") == PackageClass::kGuard, "vanilla GuardPost");
        Check(ClassifyPackageTemplate(0x0001CA00, "GuardPatrol") == PackageClass::kGuard, "vanilla GuardPatrol");
        Check(ClassifyPackageTemplate(0x0005FAD4, "SandboxAndGuard") == PackageClass::kGuard, "vanilla SandboxAndGuard");

        Check(ClassifyPackageTemplate(0x00019B2C, "Follow") == PackageClass::kFollow, "vanilla Follow");
        Check(ClassifyPackageTemplate(0x000750BE, "FollowPlayer") == PackageClass::kFollow, "vanilla FollowPlayer");
        Check(ClassifyPackageTemplate(0x000D530D, "FollowerPackageTemplate") == PackageClass::kFollow, "vanilla FollowerPackageTemplate");

        Check(ClassifyPackageTemplate(0x00016FAA, "Travel") == PackageClass::kUnsafe, "vanilla Travel unsafe");
        Check(ClassifyPackageTemplate(0x00019717, "Sleep") == PackageClass::kUnsafe, "vanilla Sleep unsafe");
        Check(ClassifyPackageTemplate(0x0003C1C4, "ForceGreet") == PackageClass::kUnsafe, "vanilla ForceGreet unsafe");
        Check(ClassifyPackageTemplate(0x00017723, "Patrol") == PackageClass::kUnsafe, "vanilla Patrol unsafe");
        Check(ClassifyPackageTemplate(0x00019714, "Eat") == PackageClass::kUnsafe, "vanilla Eat unsafe");

        // Modded template EditorID fallbacks (AI Overhaul, follower frameworks, etc.)
        Check(ClassifyPackageTemplate(0x07434564, "AIOWoodChoppingTemplate") == PackageClass::kUnsafe, "AIO woodchopping unsafe");
        Check(ClassifyPackageTemplate(0x12000001, "CustomCitySandbox") == PackageClass::kSandbox, "modded sandbox");
        Check(ClassifyPackageTemplate(0x12000002, "NFFFollowPlayer") == PackageClass::kFollow, "modded follow");
        Check(ClassifyPackageTemplate(0x12000003, "ModGuardPost") == PackageClass::kGuard, "modded guard");
        Check(ClassifyPackageTemplate(0x12000004, "QuestForceGreetSandbox") == PackageClass::kUnsafe, "unsafe token beats sandbox");
        Check(ClassifyPackageTemplate(0x12000005, "") == PackageClass::kUnsafe, "empty modded template unsafe");
    }

    void TestEditorSettingsAndHotkeys()
    {
        using namespace DynamicSitAndLean;
        Check(ResolveEditorHotkeyCode("F8") == 0x42, "F8 DIK code");
        Check(ResolveEditorHotkeyCode("f2") == 0x3C, "f2 case-insensitive DIK code");
        Check(ResolveEditorHotkeyCode("0xD2") == 0xD2, "hex Insert DIK code");
        Check(ResolveEditorHotkeyCode("invalid_key") == 0x42, "invalid key falls back to F8");
        Check(FormatDirectInputKeyCode(0x42) == "F8", "format F8");

        SettingsData s{};
        s.placementMode = PlacementMode::kManualOnly;
        s.editorHotkey = "F7";
        s.editorFreeLook = false;
        s.editorReach = 1800.0f;
        s.editorAutoAlign = false;
        s.editorSnap = true;
        s.editorGridStep = 32.0f;
        s.editorRotStepDeg = 45.0f;
        const SettingsData parsed = ParseIniText(SerializeIniText(s));
        Check(parsed.placementMode == PlacementMode::kManualOnly, "placementMode round-trip");
        Check(parsed.editorHotkey == "F7", "editorHotkey round-trip");
        Check(!parsed.editorFreeLook, "editorFreeLook round-trip");
        Check(Near(parsed.editorReach, 1800.0f, 0.2f), "editorReach round-trip");
        Check(!parsed.editorAutoAlign, "editorAutoAlign round-trip");
        Check(parsed.editorSnap, "editorSnap round-trip");
        Check(Near(parsed.editorGridStep, 32.0f, 0.2f), "editorGridStep round-trip");
        Check(Near(parsed.editorRotStepDeg, 45.0f, 0.2f), "editorRotStepDeg round-trip");

        const SettingsData clamped = ParseIniText(
            "[Editor]\niPlacementMode = 99\nsEditorHotkey = badkey\nfEditorReach = 50\nfEditorGridStep = 500\nfEditorRotStepDeg = 0\n");
        Check(clamped.placementMode == PlacementMode::kHybrid, "placementMode invalid clamp");
        Check(clamped.editorHotkey == "F8", "editorHotkey invalid fallback");
        Check(Near(clamped.editorReach, 200.0f), "editorReach lower clamp");
        Check(Near(clamped.editorGridStep, 128.0f), "editorGridStep upper clamp");
        Check(Near(clamped.editorRotStepDeg, 1.0f), "editorRotStepDeg lower clamp");
    }

    void TestPresetDataJsonRoundTrip()
    {
        using namespace DynamicSitAndLean;
        const auto split = SplitFormSpec("0x01605E~Skyrim.esm");
        Check(split.has_value() && split->first == 0x01605E && split->second == "Skyrim.esm", "SplitFormSpec interior");
        Check(!SplitFormSpec("bad-spec").has_value(), "SplitFormSpec rejects invalid");
        Check(SanitizePresetFileStem("The Bannered Mare!") == "The_Bannered_Mare", "SanitizePresetFileStem");

        std::vector<PresetEntry> entries;
        PresetEntry a{};
        a.id = "m1_001";
        a.kind = MarkerKind::kSit;
        a.cellSpec = "0x01605E~Skyrim.esm";
        a.posX = -120.5f;
        a.posY = 240.25f;
        a.posZ = 34.0f;
        a.yawDeg = 90.0f;
        a.floorZ = 68.0f;
        a.locationName = "The Bannered Mare";
        entries.push_back(a);

        PresetEntry b{};
        b.id = "m1_002";
        b.kind = MarkerKind::kRailLean;
        b.worldSpec = "0x00003C~Skyrim.esm";
        b.cellX = 5;
        b.cellY = -10;
        b.posX = 21000.0f;
        b.posY = -40000.0f;
        b.posZ = -3400.0f;
        b.yawDeg = 270.0f;
        b.floorZ = -3400.0f;
        b.label = "Bridge Rail";
        b.adopted = true;  // pinned from a single auto marker
        entries.push_back(b);

        const std::string json = SerializePresetFileJson("The Bannered Mare", entries);
        std::vector<PresetEntry> parsed;
        std::string err;
        Check(ParsePresetFileJson(json, "bannered_mare", parsed, &err), "ParsePresetFileJson ok");
        Check(parsed.size() == 2, "ParsePresetFileJson count == 2");
        if (parsed.size() == 2) {
            Check(parsed[0].IsInterior() && parsed[0].SamePose(a) && parsed[0].sourceFile == "bannered_mare", "Preset interior round-trip");
            Check(!parsed[1].IsInterior() && parsed[1].SamePose(b) && parsed[1].LocationKey() == "0x00003C~Skyrim.esm@5,-10", "Preset exterior round-trip");
        }
        if (parsed.size() == 2) {
            // The adopted flag decides whether a cell keeps auto-scanning, so it has to
            // survive a save/load cycle; a default-false read would silently turn a
            // pinned marker into a hand-authored layout and stop the cell scanning.
            Check(!parsed[0].adopted, "authored entry stays authored across a round-trip");
            Check(parsed[1].adopted, "adopted entry stays adopted across a round-trip");
        }
        std::vector<PresetEntry> legacy;
        Check(ParsePresetFileJson(
                  R"({"markers":[{"id":"m1","kind":"sit","cell":"0x01605E~Skyrim.esm",)"
                  R"("pos":[1.0,2.0,3.0],"yawDeg":0.0,"floorZ":3.0}]})",
                  "legacy", legacy, &err),
              "preset file without the adopted key still parses");
        Check(legacy.size() == 1 && !legacy[0].adopted,
              "a preset written before the flag existed counts as hand-authored");

        Check(!ParsePresetFileJson("{bad json", "x", parsed, &err), "ParsePresetFileJson rejects malformed JSON");
    }

    // Reported from a live session: SIT markers right beside a lit brazier in
    // Whiterun, and RAIL markers on a chest of drawers and on a barrel.
    void TestFireHazardNames()
    {
        using DynamicSitAndLean::IsBlacklistedName;
        using DynamicSitAndLean::IsFireHazardName;

        Check(IsFireHazardName("WRBrazierFirePit01"), "brazier/firepit must count as fire");
        Check(IsFireHazardName("CampFire01"), "campfire must count as fire");
        Check(IsFireHazardName("SmelterStatic"), "smelter must count as fire");
        Check(IsFireHazardName("Meshes\\Clutter\\Forge\\Forge01.nif"), "model path is checked too");
        Check(IsFireHazardName("HearthFire"), "hearth must count as fire");
        Check(IsFireHazardName("FXFireFlame"), "bare flame must count as fire");

        // Deliberately NOT fire: these would each carve out a 140-unit hole, and
        // a tavern is full of them.
        Check(!IsFireHazardName("CandleLantern01"), "a candle must not create an exclusion zone");
        Check(!IsFireHazardName("ChandelierCommon"), "a chandelier is overhead, not a hazard");
        Check(!IsFireHazardName("Torch01"), "a wall torch must not create an exclusion zone");
        Check(!IsFireHazardName("WoodenBench01"), "furniture is not fire");
        Check(!IsFireHazardName(""), "empty name is not fire");

        // The wide blacklist still covers what it used to; the fire list is a
        // strict subset in spirit, not a replacement.
        Check(IsBlacklistedName("CandleLantern01"), "candles stay on the hit blacklist");
        Check(IsBlacklistedName("WoodenBench01"), "benches stay on the hit blacklist");
    }

    void TestRailSurfaceExclusions()
    {
        using DynamicSitAndLean::IsBulkyObjectName;
        using DynamicSitAndLean::IsRailUnsuitableFormType;

        constexpr std::uint8_t kContainer = 28;
        constexpr std::uint8_t kMovableStatic = 34;
        constexpr std::uint8_t kStatic = 32;
        Check(IsRailUnsuitableFormType(kContainer), "a container must never be a rail");
        Check(!IsRailUnsuitableFormType(kStatic), "statics may still be rails");
        Check(!IsRailUnsuitableFormType(kMovableStatic), "movable statics may still be rails");

        // The two objects the live session actually found markers on.
        Check(IsBulkyObjectName("Dresser"), "a dresser is not a rail");
        Check(IsBulkyObjectName("Barrel01"), "a barrel is not a rail");
        Check(IsBulkyObjectName("Meshes\\Clutter\\Barrel02.nif"), "barrel model path is caught");
        Check(IsBulkyObjectName("WRCrate01"), "a crate is not a rail");
        Check(IsBulkyObjectName("ChestSmall"), "a chest is not a rail");

        // Must stay usable: the bar counter and ordinary railings were reported
        // as correct, so nothing in the list may match them.
        Check(!IsBulkyObjectName("WRFence01"), "a fence is still a rail");
        Check(!IsBulkyObjectName("RailingWood01"), "a railing is still a rail");
        Check(!IsBulkyObjectName("WRBarCounter"), "the bar counter is still a rail");
        Check(!IsBulkyObjectName("BalconyRail"), "a balcony rail is still a rail");
        Check(!IsBulkyObjectName(""), "empty name is not bulky");
    }

    void TestFireDistanceSetting()
    {
        using DynamicSitAndLean::ParseIniText;
        using DynamicSitAndLean::ScanParamsDiffer;
        using DynamicSitAndLean::SerializeIniText;
        using DynamicSitAndLean::SettingsData;

        const SettingsData def{};
        Check(Near(def.minFireDist, 140.0f), "default fMinFireDist should be 140.0");

        // Must force a rescan: a spot that was legal under a smaller radius has to
        // be re-probed, or the bad markers simply stay.
        SettingsData a{};
        SettingsData b = a;
        b.minFireDist = 200.0f;
        Check(ScanParamsDiffer(a, b), "changing fMinFireDist must trigger a rescan");

        const auto parsed = ParseIniText("[Filters]\nfMinFireDist = 999\n");
        Check(Near(parsed.minFireDist, 400.0f), "fMinFireDist must clamp to 400");

        SettingsData rt{};
        rt.minFireDist = 175.0f;
        const auto back = ParseIniText(SerializeIniText(rt));
        Check(Near(back.minFireDist, 175.0f), "fMinFireDist round-trip");
    }

    // Live session: markers standing in the Whiterun brook, which is built from
    // water statics the cell's own water height knows nothing about.
    void TestWaterNames()
    {
        using DynamicSitAndLean::IsWaterName;

        Check(IsWaterName("Meshes\\Water\\WaterPlane01.nif"), "water model path counts");
        Check(IsWaterName("WRStreamSegment01"), "stream counts");
        Check(IsWaterName("RiverShallow02"), "river counts");
        Check(IsWaterName("WaterfallTall"), "waterfall counts");
        Check(!IsWaterName("WRBench01"), "a bench is not water");
        Check(!IsWaterName(""), "empty name is not water");
    }

    // Live session: "high=796 eligible=22 pkgSkip=774 invited=0". Packages with no
    // template parent were denied outright, which is most packages in a modded
    // load order, so the director never invited anyone.
    void TestPackageProcedureClassifier()
    {
        using DynamicSitAndLean::ClassifyPackageProcedure;
        using DynamicSitAndLean::ClassifyPackageTemplate;
        using DynamicSitAndLean::PackageClass;

        // Values are PACKAGE_PROCEDURE_TYPE.
        Check(ClassifyPackageProcedure(35) == PackageClass::kSandbox, "kSandbox is interruptible");
        Check(ClassifyPackageProcedure(1) == PackageClass::kSandbox, "kExploreWander is interruptible");
        Check(ClassifyPackageProcedure(0) == PackageClass::kSandbox, "kExploreTravel is interruptible");
        Check(ClassifyPackageProcedure(23) == PackageClass::kSandbox, "kDoNothing is interruptible");
        Check(ClassifyPackageProcedure(5) == PackageClass::kSandbox, "kEat is interruptible");

        Check(ClassifyPackageProcedure(36) == PackageClass::kGuard, "kPatrol is a guard duty");
        Check(ClassifyPackageProcedure(6) == PackageClass::kFollow, "kFollowWithEscort is following");
        Check(ClassifyPackageProcedure(25) == PackageClass::kFollow, "kAccompany is following");

        // Busy: must stay denied.
        Check(ClassifyPackageProcedure(10) == PackageClass::kUnsafe, "kDialogue must stay denied");
        Check(ClassifyPackageProcedure(26) == PackageClass::kUnsafe, "kUseItemAt (crafting) must stay denied");
        Check(ClassifyPackageProcedure(4) == PackageClass::kUnsafe, "kSleep must stay denied");
        Check(ClassifyPackageProcedure(17) == PackageClass::kUnsafe, "kFlee must stay denied");
        Check(ClassifyPackageProcedure(-1) == PackageClass::kUnsafe, "kNone is not classifiable by procedure");

        // The template classifier is untouched by this change.
        Check(ClassifyPackageTemplate(0x0001C254, "Sandbox") == PackageClass::kSandbox,
              "template classifier still recognises Sandbox");
    }

    // Live session: the brook in Whiterun is one activator whose model also holds
    // the road, so its own bound spans the whole street. The engine's water
    // surfaces carry a plane instead, which is what a sloping river needs.
    void TestWaterPlaneHeight()
    {
        using DynamicSitAndLean::WaterHeightFromPlane;

        float z = 0.0f;
        // Flat water at z = -3600: normal (0,0,1), constant = -3600.
        Check(WaterHeightFromPlane(0.0f, 0.0f, 1.0f, -3600.0f, 20000.0f, -7000.0f, z),
              "a flat plane is solvable");
        Check(std::fabs(z - (-3600.0f)) < 0.01f, "flat water keeps its height anywhere");

        // Water sloping along +x: z = x - 100 means x - z = 100, normal (1,0,-1).
        Check(WaterHeightFromPlane(1.0f, 0.0f, -1.0f, 100.0f, 500.0f, 0.0f, z),
              "a sloping plane is solvable");
        Check(std::fabs(z - 400.0f) < 0.01f, "slope gives a different height downstream");
        Check(WaterHeightFromPlane(1.0f, 0.0f, -1.0f, 100.0f, 300.0f, 0.0f, z) &&
                  std::fabs(z - 200.0f) < 0.01f,
              "and the height follows x");

        // A vertical plane has no single height: must be refused, not divided by zero.
        Check(!WaterHeightFromPlane(1.0f, 0.0f, 0.0f, 50.0f, 10.0f, 10.0f, z),
              "a vertical plane is refused");
    }

    void TestWaterFootprint()
    {
        using DynamicSitAndLean::PointInAabbXY;

        // Box centred at (20803, -6655), 600 x 200 half-extents.
        Check(PointInAabbXY(20803.0f, -6655.0f, 600.0f, 200.0f, 20803.0f, -6655.0f, 0.0f),
              "the centre is inside");
        Check(PointInAabbXY(20803.0f, -6655.0f, 600.0f, 200.0f, 21400.0f, -6600.0f, 0.0f),
              "a point near the long edge is inside");
        Check(!PointInAabbXY(20803.0f, -6655.0f, 600.0f, 200.0f, 20803.0f, -7659.0f, 0.0f),
              "the bridge parapet 1000 units away is outside");
        Check(PointInAabbXY(20803.0f, -6655.0f, 600.0f, 200.0f, 20803.0f, -6870.0f, 32.0f),
              "the margin widens the footprint");
    }

    // Live session: fDirectorReach was still 260 in the user's INI, the old default,
    // and the user does not want to open a panel to change it.
    void TestSettingsMigration()
    {
        using DynamicSitAndLean::MigrateSettings;
        using DynamicSitAndLean::ParseIniText;
        using DynamicSitAndLean::SettingsData;
        using DynamicSitAndLean::kSettingsFormatVersion;

        // An INI written before the version key existed, holding the oldest default.
        auto old = ParseIniText("[Director]\nfDirectorReach = 260\n");
        Check(old.formatVersion == 1, "an INI with no version key is version 1");
        Check(MigrateSettings(old), "migration reports that it changed something");
        Check(std::fabs(old.directorReach - 900.0f) < 0.01f,
              "260 is raised all the way to the current default, not just to 400");

        // A file that stopped at version 2 holds 400 and must be raised too.
        auto v2 = ParseIniText("[General]\niSettingsVersion = 2\n[Director]\nfDirectorReach = 400\n");
        Check(v2.formatVersion == 2, "the version key is read");
        Check(MigrateSettings(v2), "a version 2 file still has a step to take");
        Check(std::fabs(v2.directorReach - 900.0f) < 0.01f, "400 is raised to 900");
        Check(old.formatVersion == kSettingsFormatVersion, "and the version is stamped");
        Check(!MigrateSettings(old), "migrating twice changes nothing");

        // A value the user chose must survive.
        auto chosen = ParseIniText("[Director]\nfDirectorReach = 180\n");
        Check(!MigrateSettings(chosen), "a deliberate value is not touched");
        Check(std::fabs(chosen.directorReach - 180.0f) < 0.01f, "and keeps its number");

        // A current file is left alone entirely.
        auto current = ParseIniText("[General]\niSettingsVersion = 4\n[Director]\nfDirectorReach = 260\n");
        Check(current.formatVersion == 4, "the current version key is read");
        Check(!MigrateSettings(current), "a current file needs no migration");
        Check(std::fabs(current.directorReach - 260.0f) < 0.01f,
              "so 260 stays when the file already knows about the change");

        // The key survives a round trip through the writer.
        const auto text = DynamicSitAndLean::SerializeIniText(SettingsData{});
        Check(text.find("iSettingsVersion = 4") != std::string::npos,
              "the writer stamps the version");
        Check(std::fabs(SettingsData{}.directorReach - 900.0f) < 0.01f,
              "the shipped default is the one the migration raises to");
        // Version 4 lowers the idle delay; an untouched 6 becomes 3, a chosen value stays.
        auto v3 = ParseIniText("[General]\niSettingsVersion = 3\n[Director]\nfNpcIdleDelaySec = 6\n");
        Check(MigrateSettings(v3), "a version 3 file still has the idle-delay step");
        Check(std::fabs(v3.npcIdleDelaySec - 3.0f) < 0.01f, "6 seconds becomes 3");
        auto v3b = ParseIniText("[General]\niSettingsVersion = 3\n[Director]\nfNpcIdleDelaySec = 10\n");
        MigrateSettings(v3b);
        Check(std::fabs(v3b.npcIdleDelaySec - 10.0f) < 0.01f, "a chosen idle delay is kept");
    }

    // Live session: in Whiterun the brook was cleared correctly, but dry SIT spots
    // on the bridge parapet went with it, and Riverwood lost every marker
    // (water 150). The plane was being extrapolated far past the water it belongs
    // to, and the footprint came from a sphere spanning the whole village.
    void TestWaterRejectRule()
    {
        using DynamicSitAndLean::WaterRejectsSpot;

        float wz = 0.0f;
        // A brook: surface at -3700, volume from -3760 to -3680.
        Check(WaterRejectsSpot(-3700.0f, true, -3760.0f, -3680.0f, -3841.0f, 24.0f, 0.3f, wz),
              "a spot 141 units under the surface is water");
        Check(std::fabs(wz - (-3700.0f)) < 0.01f, "and reports the surface height");

        // The bridge parapet: dry ground above the same brook.
        Check(!WaterRejectsSpot(-3700.0f, true, -3760.0f, -3680.0f, -3589.0f, 24.0f, 0.3f, wz),
              "ground above the surface is not water");

        // Ankle deep is not a reason to refuse a seat.
        Check(!WaterRejectsSpot(-3700.0f, true, -3760.0f, -3680.0f, -3710.0f, 24.0f, 0.3f, wz),
              "10 units of water is below the depth threshold");
        Check(WaterRejectsSpot(-3700.0f, true, -3760.0f, -3680.0f, -3730.0f, 24.0f, 0.3f, wz),
              "30 units of water is over it");

        // The bug itself: a sloping river whose plane, extended sideways, rises
        // above the bank. The plane height then leaves the volume's own slab.
        Check(!WaterRejectsSpot(-3500.0f, true, -3760.0f, -3680.0f, -3600.0f, 24.0f, 0.3f, wz),
              "a plane height above the volume is an extrapolation, not water");
        Check(!WaterRejectsSpot(-3900.0f, true, -3760.0f, -3680.0f, -3950.0f, 24.0f, 0.3f, wz),
              "and so is one below it");

        // No solvable plane: must not guess.
        Check(!WaterRejectsSpot(0.0f, false, -3760.0f, -3680.0f, -3841.0f, 24.0f, 0.3f, wz),
              "without a plane nothing is refused");

        // A streambed below a thin surface slab is still under that water.
        Check(WaterRejectsSpot(-3700.0f, true, -3710.0f, -3690.0f, -3841.0f, 24.0f, 0.3f, wz),
              "a bed below a thin slab counts, the slab is only the surface");

        // But a floor hundreds of units down is another storey, not a wet seat.
        Check(!WaterRejectsSpot(-3700.0f, true, -3760.0f, -3680.0f, -4200.0f, 24.0f, 0.3f, wz),
              "500 units below the surface is a cellar, not water");
        // The remaining live failure: the brook reports plane [0,0,1,-3520.23] with
        // a box 423 units tall. A horizontal plane inside a tall volume is the
        // reference's own z, not the sloping surface, and believing it removed dry
        // seats 250 units below it.
        Check(!WaterRejectsSpot(-3520.0f, true, -3850.0f, -3427.0f, -3589.0f, 24.0f, 1.0f, wz),
              "a flat plane in a 423-unit box is not a surface height");
        Check(!WaterRejectsSpot(-3520.0f, true, -3850.0f, -3427.0f, -3841.0f, 24.0f, 1.0f, wz),
              "and nothing under it is refused either, dry or wet");
        // A flat plane in a thin slab is an ordinary pond and still counts.
        Check(WaterRejectsSpot(-3700.0f, true, -3730.0f, -3690.0f, -3760.0f, 24.0f, 1.0f, wz),
              "a flat pond in a 40-unit slab still refuses a spot under it");
    }

    // Live session: five NPCs stood for over 30 s and never once "stood still" for
    // 6 s, so skipNotIdleYet was 120 of 120 and nobody was ever invited.
    void TestIdleAccumulation()
    {
        using DynamicSitAndLean::AccumulateIdle;

        constexpr float tick = 0.5f;
        constexpr float thr = 16.0f;

        // Standing with an idle animation: a couple of units per tick.
        float idle = 0.0f;
        for (int i = 0; i < 12; ++i) {
            idle = AccumulateIdle(idle, 2.0f, tick, thr);
        }
        Check(std::fabs(idle - 6.0f) < 0.01f, "standing reaches the 6 s threshold in 12 ticks");

        // The regression: a slow drift of 3 units a tick. Against a fixed anchor
        // this crossed 12 units after four ticks and reset forever; per tick it
        // must keep counting.
        idle = 0.0f;
        for (int i = 0; i < 20; ++i) {
            idle = AccumulateIdle(idle, 3.0f, tick, thr);
        }
        Check(idle >= 6.0f, "a slow drift still counts as standing about");

        // Walking must still reset: roughly 45-75 units in half a second.
        idle = 10.0f;
        Check(AccumulateIdle(idle, 60.0f, tick, thr) == 0.0f, "walking resets the counter");
        Check(AccumulateIdle(idle, 16.0f, tick, thr) == 0.0f, "the threshold itself resets");
        Check(AccumulateIdle(idle, 15.9f, tick, thr) > 10.0f, "just under it keeps counting");
    }

    // Live session: "fire" matched firewood, so a woodpile counted as a hazard
    // (594 hazard rejects in one village), and "door" matched outdoor.
    void TestFalseTokenMatches()
    {
        using DynamicSitAndLean::IsBlacklistedName;
        using DynamicSitAndLean::IsFireHazardName;

        Check(!IsBlacklistedName("FirewoodPile01"), "firewood is not fire");
        Check(!IsFireHazardName("WRFirewood01"), "and not a fire hazard either");
        Check(!IsBlacklistedName("OutdoorBench01"), "outdoor is not a door");
        Check(!IsBlacklistedName("WoodPileSmall"), "a woodpile is a seat");

        // The real things must still be caught.
        Check(IsBlacklistedName("CampfireLit01"), "a campfire is still banned");
        Check(IsFireHazardName("WRBrazier01"), "a brazier is still a hazard");
        Check(IsBlacklistedName("DoorWoodSingle"), "a door is still banned");
        Check(IsBlacklistedName("ForgeMarker"), "a forge is still banned");
    }

    // Live session: Adrianna sat on the Whiterun smithy bench, on top of the press.
    void TestClutteredSeat()
    {
        using DynamicSitAndLean::IsClutterFormType;
        using DynamicSitAndLean::IsClutteredSeatModel;

        // RE::FormType values in decimal.
        Check(IsClutterFormType(32), "Misc (a hammer, a tankard) is clutter");
        Check(IsClutterFormType(41), "Weapon is clutter");
        Check(IsClutterFormType(36), "MovableStatic is clutter");
        Check(IsClutterFormType(31), "Light (a standing lantern) is clutter");
        Check(!IsClutterFormType(34), "Static is the world, not clutter");
        Check(!IsClutterFormType(38), "Tree is not clutter");
        Check(!IsClutterFormType(40), "Furniture is not clutter");
        Check(!IsClutterFormType(28), "Container is handled by the rail rule, not here");

        Check(IsClutteredSeatModel("Meshes\\Clutter\\WRBlackSmithBase.nif"),
              "the smith's bench is a cluttered surface");
        Check(IsClutteredSeatModel("TanningRack01"), "so is a tanning rack");
        Check(!IsClutteredSeatModel("WRBench01"), "an ordinary bench is not");
        Check(!IsClutteredSeatModel(""), "and an empty name is not");
    }

    // Live session: a 354-unit walk ended as "Walk cancelled/timeout" at 16 s flat,
    // a limit set back when the reach was 400.
    // The tavern report: a wheel of cheese 39 units out blocked nothing under the
    // old centre-and-radius rule, while a goblet 21 units out blocked a spot. Size
    // is what decides, so these tests are about extents, not distances.
    // A ladder on the upper floor of a tavern offered a seat with nothing to sit on.
    // The rule is about shape, so these are the shapes, not the names.
    // The probe went a fixed 12 units out, which fitted one tavern preset whose
    // surface is 18 away and missed every automatic railing, which records 36.
    // A seat on the side edge of the top tread of a steep open stair. The numbers
    // are the live measurement: the bad seat in the tavern against eighteen good ones.
    void TestWallUnsuitableAndSmallFlora()
    {
        using DynamicSitAndLean::IsSmallFloraObstacle;
        using DynamicSitAndLean::IsWallUnsuitableFormType;

        // Live audit 1.3.13: wardrobes/barrels (CONT 28) and weapon racks (ACTI 24)
        // accepted wall leans; all 12 good walls were STAT (34).
        Check(IsWallUnsuitableFormType(28), "container (wardrobe/barrel) is not a wall");
        Check(IsWallUnsuitableFormType(24), "activator (weapon rack) is not a wall");
        Check(IsWallUnsuitableFormType(40), "furniture is not a wall");
        Check(IsWallUnsuitableFormType(36), "movable static is not a wall");
        Check(!IsWallUnsuitableFormType(34), "plain static wall is allowed");
        Check(!IsWallUnsuitableFormType(38), "tree trunk is allowed");

        // Temple of Kynareth planter flora (TREE 38) vs full-sized outdoor trees.
        Check(IsSmallFloraObstacle(35.0f, 35.0f, 45.0f), "planter flower/fern blocks a seat");
        Check(!IsSmallFloraObstacle(280.0f, 280.0f, 600.0f), "large outdoor tree is not clutter");
        Check(!IsSmallFloraObstacle(0.0f, 20.0f, 20.0f), "unmeasured bound decides nothing");
    }

    void TestPoorHandrail()
    {
        using DynamicSitAndLean::IsPoorHandrailModel;

        Check(IsPoorHandrailModel("Clutter\\FirewoodPileLarge01.nif"), "a pile of logs is no handrail");
        Check(IsPoorHandrailModel("rubblepile02"), "nor a pile of rubble");
        Check(!IsPoorHandrailModel("Architecture\\WRFence01.nif"), "a fence is");
        Check(!IsPoorHandrailModel("firewood01"), "and a single log is not a pile");
    }

    void TestSeatFooting()
    {
        using DynamicSitAndLean::SeatFooting;
        using DynamicSitAndLean::SeatFootingFault;

        // A good seat: floor level under both feet, the seat there across its width.
        SeatFooting good{};
        good.floorLeft = -4.0f;
        good.floorRight = -6.0f;
        good.seatLeft = 34.0f;
        good.seatRight = 34.0f;
        good.seatCentre = 34.0f;
        good.floorNear = -5.0f;
        good.floorFar = -9.0f;
        Check(SeatFootingFault(good) == nullptr, "a seat with floor under it passes");

        // The tavern stair: one foot over the stairwell at -177, the seat missing at
        // its own width, and 61 of drop ahead. Each sign alone should be enough.
        SeatFooting bad = good;
        bad.floorRight = -177.0f;
        Check(SeatFootingFault(bad) != nullptr, "a foot hanging over a stairwell fails");

        SeatFooting noSeat = good;
        noSeat.seatRight = -226.0f;
        Check(SeatFootingFault(noSeat) != nullptr, "a seat missing at its own width fails");

        SeatFooting steep = good;
        steep.floorNear = -7.0f;
        steep.floorFar = -68.0f;
        Check(SeatFootingFault(steep) != nullptr, "ground falling away by 61 fails");

        // The margins the measurement left: no good seat was below -10 under a foot,
        // and none dropped more than 37 ahead.
        SeatFooting edge = good;
        edge.floorLeft = -10.0f;
        edge.floorNear = 0.0f;
        edge.floorFar = -37.0f;
        Check(SeatFootingFault(edge) == nullptr, "the worst good seat measured still passes");

        // One good crate falls off at side 20, which is why the seat is sampled at 12.
        SeatFooting crate = good;
        crate.seatLeft = 34.0f - 15.0f;
        Check(SeatFootingFault(crate) == nullptr, "a seat 15 lower at its edge is still a seat");
    }

    void TestSurfaceProbePoints()
    {
        using namespace DynamicSitAndLean::Clearance;

        // A marker at the origin facing +Y (yaw 0) with its surface 36 ahead.
        const auto far_ = SurfaceProbePoints(0.0f, 0.0f, 0.0f, 0.0f, 36.0f);
        Check(!far_.empty(), "there is at least one probe point");
        Check(Near(far_.front().x, 0.0f, 0.01f) && Near(far_.front().y, 36.0f, 0.01f),
              "the first probe sits on the recorded surface, 36 out");
        Check(far_.size() >= 5, "and a ring around it, because a railing is thin");

        // The tavern preset: 18 out, and the probe follows it there too.
        const auto near_ = SurfaceProbePoints(0.0f, 0.0f, 0.0f, 0.0f, 18.0f);
        Check(Near(near_.front().y, 18.0f, 0.01f), "18 out is probed at 18, not at 12");

        // Facing +X, surface 36 out: the frame rotates with the marker.
        const auto east = SurfaceProbePoints(100.0f, 50.0f, 1.5707964f, 136.0f, 50.0f);
        Check(Near(east.front().x, 136.0f, 0.01f) && Near(east.front().y, 50.0f, 0.01f),
              "a marker facing east probes east");

        // Nothing recorded: fall back to a step outward, never the marker's own feet.
        const auto none = SurfaceProbePoints(0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        Check(none.front().y > 1.0f, "with no surface recorded the probe still steps out");
    }

    void TestThinTallSupport()
    {
        using DynamicSitAndLean::IsThinTallSupport;

        Check(IsThinTallSupport(44.0f, 16.0f, 220.0f), "a ladder is thin and tall");
        Check(IsThinTallSupport(14.0f, 14.0f, 180.0f), "so is a post");
        Check(!IsThinTallSupport(34.0f, 34.0f, 60.0f), "a barrel is not");
        Check(!IsThinTallSupport(40.0f, 40.0f, 120.0f), "nor is a tall crate");
        Check(!IsThinTallSupport(300.0f, 18.0f, 20.0f), "nor a long low kerb");
        Check(!IsThinTallSupport(16.0f, 16.0f, 30.0f), "nor a short narrow stump");
        Check(!IsThinTallSupport(0.0f, 0.0f, 0.0f), "and nothing measured decides nothing");

        using DynamicSitAndLean::IsSmallStatic;
        Check(IsSmallStatic(50.0f, 12.0f, 60.0f), "a shield is a small static");
        Check(IsSmallStatic(90.0f, 8.0f, 10.0f), "so is a sword lying down");
        Check(!IsSmallStatic(256.0f, 256.0f, 8.0f), "a floor tile is not");
        Check(!IsSmallStatic(400.0f, 20.0f, 20.0f), "nor a run of trim");
        Check(!IsSmallStatic(80.0f, 80.0f, 80.0f), "nor a block thick in every direction");
    }

    // A crash log from a Russian install: nlohmann threw
    // "[json.exception.type_error.316] invalid UTF-8 byte at index 28: 0x72" out of
    // the telemetry dump and took the game down. Index 28 of
    // "no free marker in reach: '<name>'" is the fourth letter of the NPC's name.
    void TestUtf8()
    {
        using DynamicSitAndLean::IsValidUtf8;
        using DynamicSitAndLean::SanitizeUtf8;

        Check(IsValidUtf8(""), "empty text is valid");
        Check(IsValidUtf8("Vantus Loreius"), "plain ASCII is valid");
        // "Лорейус" in UTF-8.
        Check(IsValidUtf8("\xD0\x9B\xD0\xBE\xD1\x80\xD0\xB5\xD0\xB9\xD1\x83\xD1\x81"),
              "Cyrillic in UTF-8 is valid");
        // The same name in Windows-1251, which is what the game hands out.
        Check(!IsValidUtf8("\xCB\xEE\xF0\xE5\xE9\xF3\xF1"),
              "the same name in the game's code page is not");
        Check(!IsValidUtf8("\xD0"), "a lead byte with nothing after it is not");
        Check(!IsValidUtf8("\x80\x80"), "a bare continuation byte is not");
        Check(!IsValidUtf8("\xC0\xAF"), "an overlong form is not");
        Check(!IsValidUtf8("\xED\xA0\x80"), "a surrogate half is not");
        Check(!IsValidUtf8("\xF5\x80\x80\x80"), "and nothing past U+10FFFF is");

        // Whatever comes in, what comes out can be serialised.
        Check(IsValidUtf8(SanitizeUtf8("\xCB\xEE\xF0\xE5\xE9\xF3\xF1")),
              "sanitising code-page bytes gives valid UTF-8");
        Check(SanitizeUtf8("Loreius") == "Loreius", "and leaves ASCII alone");
        const std::string mixed = SanitizeUtf8("no free marker in reach: '\xCB\xEE\xF0'");
        Check(IsValidUtf8(mixed), "a composed message survives too");
        Check(mixed.find("no free marker in reach") == 0, "with its readable part intact");
    }

    void TestSpotClearance()
    {
        using namespace DynamicSitAndLean::Clearance;

        // Two squares side by side, touching but not overlapping.
        Check(!RectsOverlap(0.0f, 0.0f, 10.0f, 10.0f, 0.0f,
                            21.0f, 0.0f, 10.0f, 10.0f, 0.0f),
              "boxes 21 apart with 10+10 reach do not overlap");
        Check(RectsOverlap(0.0f, 0.0f, 10.0f, 10.0f, 0.0f,
                           19.0f, 0.0f, 10.0f, 10.0f, 0.0f),
              "boxes 19 apart do overlap");
        // Rotated 45 degrees a square reaches 14.1 along the axis instead of 10, so
        // at a gap of 23 the turned box touches where the square one does not.
        Check(!RectsOverlap(0.0f, 0.0f, 10.0f, 10.0f, 0.0f,
                            23.0f, 0.0f, 10.0f, 10.0f, 0.0f),
              "two squares 23 apart stay clear");
        Check(RectsOverlap(0.0f, 0.0f, 10.0f, 10.0f, 0.0f,
                           23.0f, 0.0f, 10.0f, 10.0f, 0.7853982f),
              "but a box turned 45 degrees reaches in");
        Check(!RectsOverlap(0.0f, 0.0f, 10.0f, 10.0f, 0.0f,
                            26.0f, 0.0f, 10.0f, 10.0f, 0.7853982f),
              "and 26 is past even its corner");

        // The railing in the tavern: the counter top is 74 above the marker, and the
        // wine, the cheese and the bread stand on it between 21 and 39 units out.
        const auto rail = VolumesForRailLean(74.0f);
        auto onCounter = [&](float fwd, float side, float half) {
            Obstacle o{ fwd, side, half, half, 0.0f, 74.0f, 74.0f + 12.0f };
            for (const auto& v : rail) {
                if (Overlaps(v, o)) { return ZoneName(v.zone); }
            }
            return std::string_view{ "none" };
        };
        Check(onCounter(-21.0f, 11.0f, 5.0f) == "hands", "the wine bottle is under the hands");
        Check(onCounter(-24.0f, -38.0f, 6.0f) == "hands", "the bread is too");
        // The cheese wheel's centre is 39 out, past the 25-unit zone, but it is wide.
        Check(onCounter(-39.0f, -5.0f, 18.0f) == "hands", "the wide cheese wheel still reaches in");
        Check(onCounter(-39.0f, -5.0f, 4.0f) == "none", "something small in the same place does not");

        // A basket on the floor in front of a wall lean: its centre is at z 1, which
        // a floor test would dismiss, but it stands 30 tall.
        const auto wall = VolumesForWallLean();
        Obstacle basket{ -1.0f, -8.0f, 14.0f, 14.0f, 0.0f, 1.0f, 31.0f };
        Check(Overlaps(wall.front(), basket), "a basket under the feet blocks a wall lean");
        Obstacle rug{ 0.0f, 0.0f, 60.0f, 60.0f, 0.0f, -1.0f, 2.0f };
        Check(!Overlaps(wall.front(), rug), "a rug does not");

        // A tall object standing on a seat: the old 25-unit ceiling missed it.
        const auto sit = VolumesForSit(0.0f);
        Obstacle candlestick{ 0.0f, 0.0f, 4.0f, 4.0f, 0.0f, 0.0f, 48.0f };
        Check(Overlaps(sit.front(), candlestick), "a tall object on the seat blocks it");

        // Marker frame: an object straight ahead of a marker facing +X (yaw 90).
        Obstacle out{};
        ToMarkerFrame(100.0f, 200.0f, 50.0f, 1.5707964f,
                      130.0f, 200.0f, 60.0f, 5.0f, 5.0f, 10.0f, 1.5707964f, out);
        Check(Near(out.fwd, 30.0f, 0.01f), "30 units along the marker's facing is fwd 30");
        Check(Near(out.side, 0.0f, 0.01f), "and no sideways offset");
        Check(Near(out.zMin, 0.0f, 0.01f) && Near(out.zMax, 20.0f, 0.01f),
              "the object's own height becomes the z span");
    }

    void TestWalkTimeout()
    {
        using DynamicSitAndLean::WalkTimeoutForDistance;

        Check(WalkTimeoutForDistance(0.0f) == 8000, "the floor is 8 seconds");
        Check(WalkTimeoutForDistance(354.0f) == 13900, "354 units gets about 14 seconds");
        Check(WalkTimeoutForDistance(900.0f) == 23000, "900 units gets 23 seconds");
        Check(WalkTimeoutForDistance(5000.0f) == 45000, "and the ceiling is 45 seconds");
        Check(WalkTimeoutForDistance(-10.0f) == 8000, "a negative distance cannot shorten it");
    }

    void TestSettingsVersionAndScanDirty()
    {
        using namespace DynamicSitAndLean;
        SettingsData def{};
        Check(Near(def.directorReach, 900.0f), "default directorReach should be 900.0");

        auto& settings = Settings::Get();
        settings.Apply(def);
        (void)settings.ConsumeScanDirty();

        const std::uint64_t v0 = settings.GetVersion();
        SettingsData cosmetic = def;
        cosmetic.debugDraw = !def.debugDraw;
        settings.Apply(cosmetic);
        Check(settings.GetVersion() == v0 + 1, "Settings::Apply must increment version on cosmetic change");
        Check(!settings.ConsumeScanDirty(), "cosmetic change must not set scanDirty");

        const std::uint64_t v1 = settings.GetVersion();
        SettingsData geom = cosmetic;
        geom.minMarkerSpacing = def.minMarkerSpacing + 10.0f;
        settings.Apply(geom);
        Check(settings.GetVersion() == v1 + 1, "Settings::Apply must increment version on scan change");
        Check(settings.ConsumeScanDirty(), "scan-affecting change must set scanDirty");
        Check(!settings.ConsumeScanDirty(), "ConsumeScanDirty must clear flag after read");

        // Restore defaults for cleanliness
        settings.Apply(def);
        (void)settings.ConsumeScanDirty();
    }
}

int main()
{
    TestMathYawRoundTrip();
    TestBlacklist();
    TestSettingsRoundTripAndClamp();
    TestScanParamsDiffer();
    TestGridNeighbourhoodCoversRadius();
    TestNavMeshGeometryAndGrid();
    TestPackageTemplateClassifier();
    TestEditorSettingsAndHotkeys();
    TestPresetDataJsonRoundTrip();
    TestSettingsVersionAndScanDirty();
    TestFireHazardNames();
    TestRailSurfaceExclusions();
    TestFireDistanceSetting();
    TestWaterNames();
    TestPackageProcedureClassifier();
    TestWaterPlaneHeight();
    TestWaterFootprint();
    TestSettingsMigration();
    TestWaterRejectRule();
    TestIdleAccumulation();
    TestFalseTokenMatches();
    TestClutteredSeat();
    TestWalkTimeout();
    TestSpotClearance();
    TestUtf8();
    TestThinTallSupport();
    TestSurfaceProbePoints();
    TestSeatFooting();
    TestPoorHandrail();
    TestWallUnsuitableAndSmallFlora();
    if (g_failures > 0) {
        std::fprintf(stderr, "DynamicSitAndLeanTests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::printf("DynamicSitAndLeanTests PASSED\n");
    return 0;
}
