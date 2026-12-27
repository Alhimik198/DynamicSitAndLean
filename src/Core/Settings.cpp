#ifndef DSL_UNIT_TEST
#include "PCH.h"
#endif

#include "Core/Settings.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>

#ifdef DSL_UNIT_TEST
#include <Windows.h>
#endif

namespace DynamicSitAndLean
{
    namespace
    {
        std::string_view Trim(std::string_view s) noexcept
        {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
                s.remove_prefix(1);
            }
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
                s.remove_suffix(1);
            }
            return s;
        }

        std::string ToLowerAscii(std::string_view s)
        {
            std::string out;
            out.reserve(s.size());
            for (unsigned char c : s) {
                out.push_back(static_cast<char>(std::tolower(c)));
            }
            return out;
        }

        bool ParseBool(std::string_view v, bool fallback) noexcept
        {
            const auto low = ToLowerAscii(Trim(v));
            if (low == "1" || low == "true" || low == "yes" || low == "on") {
                return true;
            }
            if (low == "0" || low == "false" || low == "no" || low == "off") {
                return false;
            }
            return fallback;
        }

        int ParseInt(std::string_view v, int fallback) noexcept
        {
            v = Trim(v);
            int val = fallback;
            auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), val);
            return (ec == std::errc{} && ptr == v.data() + v.size()) ? val : fallback;
        }

        float ParseFloat(std::string_view v, float fallback) noexcept
        {
            std::string tmp(Trim(v));
            if (tmp.empty()) {
                return fallback;
            }
            char* endPtr = nullptr;
            const float val = std::strtof(tmp.c_str(), &endPtr);
            if (endPtr != tmp.c_str() + tmp.size() || !std::isfinite(val)) {
                return fallback;
            }
            return val;
        }

        std::filesystem::path IniFilePath()
        {
            wchar_t buf[MAX_PATH]{};
            HMODULE self = nullptr;
            GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&IniFilePath),
                &self);
            GetModuleFileNameW(self, buf, MAX_PATH);
            return std::filesystem::path(buf).parent_path() / L"DynamicSitAndLean.ini";
        }
    }

    void ClampSettings(SettingsData& d) noexcept
    {
        d.maxActiveMarkers = std::clamp(d.maxActiveMarkers, 4, 256);
        d.maxMarkersPerCell = std::clamp(d.maxMarkersPerCell, 2, d.maxActiveMarkers);
        d.scanRadius = std::clamp(d.scanRadius, 300.0f, 4096.0f);
        d.despawnRadius = std::clamp(d.despawnRadius, d.scanRadius + 200.0f, 8192.0f);
        d.rayBudgetPerFrame = std::clamp(d.rayBudgetPerFrame, 4, 128);
        d.scanCooldownSec = std::clamp(d.scanCooldownSec, 0.0f, 5.0f);

        d.minSitHeight = std::clamp(d.minSitHeight, 10.0f, 55.0f);
        d.maxSitHeight = std::clamp(d.maxSitHeight, d.minSitHeight + 4.0f, 70.0f);
        d.seatZOffset = std::clamp(d.seatZOffset, -20.0f, 20.0f);
        d.seatEdgeInset = std::clamp(d.seatEdgeInset, 6.0f, 36.0f);
        d.maxSeatSlopeDeg = std::clamp(d.maxSeatSlopeDeg, 2.0f, 35.0f);
        d.minHeadroom = std::clamp(d.minHeadroom, 50.0f, 150.0f);
        d.wallStandOffset = std::clamp(d.wallStandOffset, 8.0f, 40.0f);
        d.railStandOffset = std::clamp(d.railStandOffset, 12.0f, 48.0f);
        d.minRailHeight = std::clamp(d.minRailHeight, 30.0f, 75.0f);
        d.maxRailHeight = std::clamp(d.maxRailHeight, d.minRailHeight + 6.0f, 105.0f);
        d.maxWallTiltDeg = std::clamp(d.maxWallTiltDeg, 2.0f, 30.0f);
        d.minPassageClearance = std::clamp(d.minPassageClearance, 40.0f, 220.0f);

        d.minMarkerSpacing = std::clamp(d.minMarkerSpacing, 40.0f, 300.0f);
        d.minVanillaMarkerDist = std::clamp(d.minVanillaMarkerDist, 0.0f, 300.0f);
        d.minDoorDist = std::clamp(d.minDoorDist, 0.0f, 300.0f);
        d.minFireDist = std::clamp(d.minFireDist, 0.0f, 400.0f);
        d.maxNavMeshDist = std::clamp(d.maxNavMeshDist, 16.0f, 200.0f);

        d.directorMode = (d.directorMode == DirectorMode::kNativeSandboxOnly)
            ? DirectorMode::kNativeSandboxOnly
            : DirectorMode::kHybridDirector;
        d.language = (d.language == Language::kEnglish) ? Language::kEnglish : Language::kRussian;
        d.npcIdleDelaySec = std::clamp(d.npcIdleDelaySec, 1.0f, 60.0f);
        d.directorReach = std::clamp(d.directorReach, 80.0f, 2000.0f);
        d.directorChance = std::clamp(d.directorChance, 0.0f, 1.0f);
        d.maxDirectedNPCs = std::clamp(d.maxDirectedNPCs, 1, 32);
        d.npcCooldownSec = std::clamp(d.npcCooldownSec, 5.0f, 300.0f);
        d.maxStayDurationSec = std::clamp(d.maxStayDurationSec, 10.0f, 600.0f);

        const int pm = static_cast<int>(d.placementMode);
        if (pm < static_cast<int>(PlacementMode::kHybrid) || pm > static_cast<int>(PlacementMode::kManualOnly)) {
            d.placementMode = PlacementMode::kHybrid;
        }
        if (d.editorHotkey.empty() || !ParseDirectInputKeySpec(d.editorHotkey).has_value()) {
            d.editorHotkey = "F8";
        }
        d.editorReach = std::clamp(d.editorReach, 200.0f, 4000.0f);
        d.editorGridStep = std::clamp(d.editorGridStep, 1.0f, 128.0f);
        d.editorRotStepDeg = std::clamp(d.editorRotStepDeg, 1.0f, 90.0f);

        d.debugMaxDistance = std::clamp(d.debugMaxDistance, 250.0f, 5000.0f);
    }

    SettingsData ParseIniText(std::string_view text, const SettingsData& base)
    {
        SettingsData d = base;
        // Until the text says otherwise this is a file written before the version
        // key existed; the parser below raises it when the key is there.
        d.formatVersion = 1;
        std::string section;

        std::size_t pos = 0;
        while (pos < text.size()) {
            std::size_t end = text.find('\n', pos);
            if (end == std::string_view::npos) {
                end = text.size();
            }
            std::string_view line = text.substr(pos, end - pos);
            pos = (end < text.size()) ? end + 1 : text.size();

            // Strip UTF-8 BOM on first line if present
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.remove_prefix(3);
            }

            line = Trim(line);
            if (line.empty() || line.front() == ';' || line.front() == '#') {
                continue;
            }
            if (line.front() == '[' && line.back() == ']') {
                section = ToLowerAscii(Trim(line.substr(1, line.size() - 2)));
                continue;
            }
            const std::size_t eq = line.find('=');
            if (eq == std::string_view::npos) {
                continue;
            }
            const std::string key = ToLowerAscii(Trim(line.substr(0, eq)));
            std::string_view val = line.substr(eq + 1);
            if (const auto semi = val.find(';'); semi != std::string_view::npos) {
                val = val.substr(0, semi);
            }
            val = Trim(val);

            // A file-level key: accepted in whatever section it lands in, so moving
            // it later cannot silently turn migration back on.
            if (key == "isettingsversion") {
                d.formatVersion = ParseInt(val, 1);
            } else if (section == "general") {
                if (key == "benabled") d.enabled = ParseBool(val, d.enabled);
                else if (key == "benablesit") d.enableSit = ParseBool(val, d.enableSit);
                else if (key == "benablewalllean") d.enableWallLean = ParseBool(val, d.enableWallLean);
                else if (key == "benableraillean") d.enableRailLean = ParseBool(val, d.enableRailLean);
                else if (key == "ballowtreelean") d.allowTreeLean = ParseBool(val, d.allowTreeLean);
                else if (key == "ilanguage") d.language = static_cast<Language>(ParseInt(val, static_cast<int>(d.language)));
                else if (key == "imaxactivemarkers") d.maxActiveMarkers = ParseInt(val, d.maxActiveMarkers);
                else if (key == "imaxmarkerspercell") d.maxMarkersPerCell = ParseInt(val, d.maxMarkersPerCell);
                else if (key == "fscanradius") d.scanRadius = ParseFloat(val, d.scanRadius);
                else if (key == "fdespawnradius") d.despawnRadius = ParseFloat(val, d.despawnRadius);
                else if (key == "iraybudgetperframe") d.rayBudgetPerFrame = ParseInt(val, d.rayBudgetPerFrame);
                else if (key == "fscancooldownsec") d.scanCooldownSec = ParseFloat(val, d.scanCooldownSec);
                else if (key == "bdebuglog") d.debugLog = ParseBool(val, d.debugLog);
            } else if (section == "geometry") {
                if (key == "fminsitheight") d.minSitHeight = ParseFloat(val, d.minSitHeight);
                else if (key == "fmaxsitheight") d.maxSitHeight = ParseFloat(val, d.maxSitHeight);
                else if (key == "fseatzoffset") d.seatZOffset = ParseFloat(val, d.seatZOffset);
                else if (key == "fseatedgeinset") d.seatEdgeInset = ParseFloat(val, d.seatEdgeInset);
                else if (key == "fmaxseatslopedeg") d.maxSeatSlopeDeg = ParseFloat(val, d.maxSeatSlopeDeg);
                else if (key == "fminheadroom") d.minHeadroom = ParseFloat(val, d.minHeadroom);
                else if (key == "fwallstandoffset") d.wallStandOffset = ParseFloat(val, d.wallStandOffset);
                else if (key == "frailstandoffset") d.railStandOffset = ParseFloat(val, d.railStandOffset);
                else if (key == "fminrailheight") d.minRailHeight = ParseFloat(val, d.minRailHeight);
                else if (key == "fmaxrailheight") d.maxRailHeight = ParseFloat(val, d.maxRailHeight);
                else if (key == "fmaxwalltiltdeg") d.maxWallTiltDeg = ParseFloat(val, d.maxWallTiltDeg);
                else if (key == "fminpassageclearance") d.minPassageClearance = ParseFloat(val, d.minPassageClearance);
            } else if (section == "filters") {
                if (key == "fminmarkerspacing") d.minMarkerSpacing = ParseFloat(val, d.minMarkerSpacing);
                else if (key == "fminvanillamarkerdist") d.minVanillaMarkerDist = ParseFloat(val, d.minVanillaMarkerDist);
                else if (key == "fmindoorDist" || key == "fmindoordist") d.minDoorDist = ParseFloat(val, d.minDoorDist);
                else if (key == "fminfiredist") d.minFireDist = ParseFloat(val, d.minFireDist);
                else if (key == "brequirenavmesh") d.requireNavMesh = ParseBool(val, d.requireNavMesh);
                else if (key == "fmaxnavmeshdist") d.maxNavMeshDist = ParseFloat(val, d.maxNavMeshDist);
                else if (key == "ballowinteriors") d.allowInteriors = ParseBool(val, d.allowInteriors);
                else if (key == "ballowexteriors") d.allowExteriors = ParseBool(val, d.allowExteriors);
            } else if (section == "director") {
                if (key == "idirectormode") d.directorMode = static_cast<DirectorMode>(ParseInt(val, static_cast<int>(d.directorMode)));
                else if (key == "fnpcidledelaysec") d.npcIdleDelaySec = ParseFloat(val, d.npcIdleDelaySec);
                else if (key == "fdirectorreach") d.directorReach = ParseFloat(val, d.directorReach);
                else if (key == "fdirectorchance") d.directorChance = ParseFloat(val, d.directorChance);
                else if (key == "imaxdirectednpcs") d.maxDirectedNPCs = ParseInt(val, d.maxDirectedNPCs);
                else if (key == "fnpccooldownsec") d.npcCooldownSec = ParseFloat(val, d.npcCooldownSec);
                else if (key == "fmaxstaydurationsec") d.maxStayDurationSec = ParseFloat(val, d.maxStayDurationSec);
                else if (key == "ballowfollowers") d.allowFollowers = ParseBool(val, d.allowFollowers);
                else if (key == "ballowguards") d.allowGuards = ParseBool(val, d.allowGuards);
            } else if (section == "editor") {
                if (key == "iplacementmode") d.placementMode = static_cast<PlacementMode>(ParseInt(val, static_cast<int>(d.placementMode)));
                else if (key == "bskipautoinpresetcells") { /* retired in 1.2.0: auto and hand-placed markers always coexist */ }
                else if (key == "seditorhotkey" && !val.empty()) d.editorHotkey = std::string(val);
                else if (key == "beditorfreelook") d.editorFreeLook = ParseBool(val, d.editorFreeLook);
                else if (key == "feditorreach") d.editorReach = ParseFloat(val, d.editorReach);
                else if (key == "beditorautoalign") d.editorAutoAlign = ParseBool(val, d.editorAutoAlign);
                else if (key == "beditorsnap") d.editorSnap = ParseBool(val, d.editorSnap);
                else if (key == "feditorgridstep") d.editorGridStep = ParseFloat(val, d.editorGridStep);
                else if (key == "feditorrotstepdeg") d.editorRotStepDeg = ParseFloat(val, d.editorRotStepDeg);
            } else if (section == "debug") {
                if (key == "bdebugdraw") d.debugDraw = ParseBool(val, d.debugDraw);
                else if (key == "bdebugshowsit") d.debugShowSit = ParseBool(val, d.debugShowSit);
                else if (key == "bdebugshowwall") d.debugShowWall = ParseBool(val, d.debugShowWall);
                else if (key == "bdebugshowrail") d.debugShowRail = ParseBool(val, d.debugShowRail);
                else if (key == "bdebugshowlabels") d.debugShowLabels = ParseBool(val, d.debugShowLabels);
                else if (key == "bdebugshowarrows") d.debugShowArrows = ParseBool(val, d.debugShowArrows);
                else if (key == "bdebugshowrejected") d.debugShowRejected = ParseBool(val, d.debugShowRejected);
                else if (key == "fdebugmaxdistance") d.debugMaxDistance = ParseFloat(val, d.debugMaxDistance);
            }
        }

        ClampSettings(d);
        return d;
    }

    std::string SerializeIniText(const SettingsData& d)
    {
        return std::format(
            "; Dynamic Sit & Lean configuration file.\n"
            "; Settings can also be edited live via SKSE Menu Framework.\n"
            "\n"
            "[General]\n"
            "; iSettingsVersion lets an update raise a default this file predates.\n"
            "; Do not edit it by hand.\n"
            "iSettingsVersion = {}\n"
            "bEnabled = {}\n"
            "bEnableSit = {}\n"
            "bEnableWallLean = {}\n"
            "bEnableRailLean = {}\n"
            "bAllowTreeLean = {}\n"
            "; 0 = English, 1 = Russian\n"
            "iLanguage = {}\n"
            "iMaxActiveMarkers = {}\n"
            "iMaxMarkersPerCell = {}\n"
            "fScanRadius = {:.1f}\n"
            "fDespawnRadius = {:.1f}\n"
            "iRayBudgetPerFrame = {}\n"
            "fScanCooldownSec = {:.2f}\n"
            "bDebugLog = {}\n"
            "\n"
            "[Geometry]\n"
            "fMinSitHeight = {:.1f}\n"
            "fMaxSitHeight = {:.1f}\n"
            "fSeatZOffset = {:.1f}\n"
            "fSeatEdgeInset = {:.1f}\n"
            "fMaxSeatSlopeDeg = {:.1f}\n"
            "fMinHeadroom = {:.1f}\n"
            "fWallStandOffset = {:.1f}\n"
            "fRailStandOffset = {:.1f}\n"
            "fMinRailHeight = {:.1f}\n"
            "fMaxRailHeight = {:.1f}\n"
            "fMaxWallTiltDeg = {:.1f}\n"
            "fMinPassageClearance = {:.1f}\n"
            "\n"
            "[Filters]\n"
            "fMinMarkerSpacing = {:.1f}\n"
            "fMinVanillaMarkerDist = {:.1f}\n"
            "fMinDoorDist = {:.1f}\n"
            "fMinFireDist = {:.1f}\n"
            "bRequireNavMesh = {}\n"
            "fMaxNavMeshDist = {:.1f}\n"
            "bAllowInteriors = {}\n"
            "bAllowExteriors = {}\n"
            "\n"
            "[Director]\n"
            "; 0 = Native Sandbox Only, 1 = Hybrid (Sandbox + Gentle Idle Director)\n"
            "iDirectorMode = {}\n"
            "fNpcIdleDelaySec = {:.1f}\n"
            "fDirectorReach = {:.1f}\n"
            "fDirectorChance = {:.2f}\n"
            "iMaxDirectedNPCs = {}\n"
            "fNpcCooldownSec = {:.1f}\n"
            "fMaxStayDurationSec = {:.1f}\n"
            "bAllowFollowers = {}\n"
            "bAllowGuards = {}\n"
            "\n"
            "[Editor]\n"
            "; 0 = Hybrid (Presets + Auto), 1 = Auto Only, 2 = Manual / Presets Only\n"
            "iPlacementMode = {}\n"
            "sEditorHotkey = {}\n"
            "bEditorFreeLook = {}\n"
            "fEditorReach = {:.1f}\n"
            "bEditorAutoAlign = {}\n"
            "bEditorSnap = {}\n"
            "fEditorGridStep = {:.1f}\n"
            "fEditorRotStepDeg = {:.1f}\n"
            "\n"
            "[Debug]\n"
            "bDebugDraw = {}\n"
            "bDebugShowSit = {}\n"
            "bDebugShowWall = {}\n"
            "bDebugShowRail = {}\n"
            "bDebugShowLabels = {}\n"
            "bDebugShowArrows = {}\n"
            "bDebugShowRejected = {}\n"
            "fDebugMaxDistance = {:.1f}\n",
            kSettingsFormatVersion,
            d.enabled ? 1 : 0,
            d.enableSit ? 1 : 0,
            d.enableWallLean ? 1 : 0,
            d.enableRailLean ? 1 : 0,
            d.allowTreeLean ? 1 : 0,
            static_cast<int>(d.language),
            d.maxActiveMarkers,
            d.maxMarkersPerCell,
            d.scanRadius,
            d.despawnRadius,
            d.rayBudgetPerFrame,
            d.scanCooldownSec,
            d.debugLog ? 1 : 0,
            d.minSitHeight,
            d.maxSitHeight,
            d.seatZOffset,
            d.seatEdgeInset,
            d.maxSeatSlopeDeg,
            d.minHeadroom,
            d.wallStandOffset,
            d.railStandOffset,
            d.minRailHeight,
            d.maxRailHeight,
            d.maxWallTiltDeg,
            d.minPassageClearance,
            d.minMarkerSpacing,
            d.minVanillaMarkerDist,
            d.minDoorDist,
            d.minFireDist,
            d.requireNavMesh ? 1 : 0,
            d.maxNavMeshDist,
            d.allowInteriors ? 1 : 0,
            d.allowExteriors ? 1 : 0,
            static_cast<int>(d.directorMode),
            d.npcIdleDelaySec,
            d.directorReach,
            d.directorChance,
            d.maxDirectedNPCs,
            d.npcCooldownSec,
            d.maxStayDurationSec,
            d.allowFollowers ? 1 : 0,
            d.allowGuards ? 1 : 0,
            static_cast<int>(d.placementMode),
            d.editorHotkey,
            d.editorFreeLook ? 1 : 0,
            d.editorReach,
            d.editorAutoAlign ? 1 : 0,
            d.editorSnap ? 1 : 0,
            d.editorGridStep,
            d.editorRotStepDeg,
            d.debugDraw ? 1 : 0,
            d.debugShowSit ? 1 : 0,
            d.debugShowWall ? 1 : 0,
            d.debugShowRail ? 1 : 0,
            d.debugShowLabels ? 1 : 0,
            d.debugShowArrows ? 1 : 0,
            d.debugShowRejected ? 1 : 0,
            d.debugMaxDistance);
    }

    namespace
    {
        bool ContainsAsciiCI(std::string_view haystack, std::string_view needle) noexcept
        {
            if (needle.empty()) {
                return true;
            }
            if (haystack.size() < needle.size()) {
                return false;
            }
            const std::size_t limit = haystack.size() - needle.size();
            for (std::size_t i = 0; i <= limit; ++i) {
                bool match = true;
                for (std::size_t j = 0; j < needle.size(); ++j) {
                    const unsigned char ch = static_cast<unsigned char>(haystack[i + j]);
                    const unsigned char cn = static_cast<unsigned char>(needle[j]);
                    if (std::tolower(ch) != std::tolower(cn)) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    return true;
                }
            }
            return false;
        }
    }

    namespace
    {
        // Words that contain a banned token but are not the banned thing. The list
        // is matched by substring, so "fire" used to catch a woodpile (firewood)
        // and "door" caught anything outdoor: in a live test the hazard filter
        // refused 594 spots in Riverwood, a village full of firewood.
        bool IsFalseTokenMatch(std::string_view text) noexcept
        {
            static constexpr std::array<std::string_view, 6> kNotBanned{
                "firewood", "fire wood", "woodpile", "outdoor", "outdoors", "indoor"
            };
            for (const auto token : kNotBanned) {
                if (ContainsAsciiCI(text, token)) {
                    return true;
                }
            }
            return false;
        }
    }

    bool IsBlacklistedName(std::string_view text) noexcept
    {
        if (text.empty()) {
            return false;
        }
        if (IsFalseTokenMatch(text)) {
            // A woodpile is a seat, not a hazard; a door's name is not "outdoor".
            return false;
        }

        static constexpr std::array<std::string_view, 25> kBanned{
            "fire", "flame", "brazier", "forge", "smelter",
            "trap", "spike", "door", "gate", "bed",
            "chair", "bench", "stool", "throne", "cart",
            "water", "lava", "campfire", "candle", "chandelier",
            "anvil", "grindstone", "workbench", "alchemy", "enchant"
        };
        for (const auto token : kBanned) {
            if (ContainsAsciiCI(text, token)) {
                return true;
            }
        }
        return false;
    }

    bool IsFireHazardName(std::string_view text) noexcept
    {
        if (text.empty()) {
            return false;
        }
        // Only things that actually burn and are big enough to matter at a
        // distance. Candles, torches and chandeliers are left out: they are small
        // or overhead, and excluding every seat within 140 units of one would
        // empty most taverns.
        static constexpr std::array<std::string_view, 14> kFire{
            "firepit", "campfire", "bonfire", "brazier", "forge",
            "smelter", "hearth", "fireplace", "burningbarrel", "coals",
            "embers", "lava", "firebowl", "firebarrel"
        };
        if (IsFalseTokenMatch(text)) {
            return false;
        }
        for (const auto token : kFire) {
            if (ContainsAsciiCI(text, token)) {
                return true;
            }
        }
        // Bare "fire" and "flame" last, so the longer, more specific tokens above
        // are what a reader sees first. "firewood" matches too; a woodpile is
        // harmless, but excluding it costs one seat and risks nothing.
        return ContainsAsciiCI(text, "fire") || ContainsAsciiCI(text, "flame");
    }

    bool IsBulkyObjectName(std::string_view text) noexcept
    {
        if (text.empty()) {
            return false;
        }
        static constexpr std::array<std::string_view, 16> kBulky{
            "barrel", "crate", "chest", "strongbox", "sack",
            "basket", "urn", "pot", "cupboard", "dresser",
            "wardrobe", "drawer", "coffin", "sarcophagus", "bucket",
            "knapsack"
        };
        for (const auto token : kBulky) {
            if (ContainsAsciiCI(text, token)) {
                return true;
            }
        }
        return false;
    }

    bool MigrateSettings(SettingsData& d) noexcept
    {
        if (d.formatVersion >= kSettingsFormatVersion) {
            return false;
        }
        bool changed = false;
        if (d.formatVersion < 2) {
            // fDirectorReach was 260 and is now 400. Only lift a file that still
            // holds the old default: a different number was chosen deliberately.
            if (std::fabs(d.directorReach - 260.0f) < 0.5f) {
                d.directorReach = 400.0f;
                changed = true;
            }
        }
        if (d.formatVersion < 4) {
            if (std::fabs(d.npcIdleDelaySec - 6.0f) < 0.05f) {
                d.npcIdleDelaySec = 3.0f;
                changed = true;
            }
        }
        if (d.formatVersion < 3) {
            // Both previous defaults are raised: a file that never saw version 2
            // still holds 260 and would otherwise be left at 400 by the step above.
            if (std::fabs(d.directorReach - 260.0f) < 0.5f ||
                std::fabs(d.directorReach - 400.0f) < 0.5f) {
                d.directorReach = 900.0f;
                changed = true;
            }
        }
        d.formatVersion = kSettingsFormatVersion;
        return changed;
    }

    bool IsWaterName(std::string_view text) noexcept
    {
        if (text.empty()) {
            return false;
        }
        static constexpr std::array<std::string_view, 6> kWater{
            "water", "stream", "river", "waterfall", "marsh", "pond"
        };
        for (const auto token : kWater) {
            if (ContainsAsciiCI(text, token)) {
                return true;
            }
        }
        return false;
    }

    const char* SeatFootingFault(const SeatFooting& f) noexcept
    {
        // Both feet need floor under them. On the bad seat one side read -7 and the
        // other -177: the second foot hangs over the stairwell. No good seat was
        // ever below -10 on either side.
        constexpr float kFootDrop = -24.0f;
        if (f.floorLeft < kFootDrop || f.floorRight < kFootDrop) {
            return "no floor under one foot";
        }

        // The seat has to be there across its width, not only on the centre line.
        // Compared against the seat the rays already found rather than against a
        // fixed height, so this holds wherever the marker sits relative to it.
        constexpr float kSeatSpread = 20.0f;
        if (std::fabs(f.seatLeft - f.seatCentre) > kSeatSpread ||
            std::fabs(f.seatRight - f.seatCentre) > kSeatSpread) {
            return "the seat is not there at its own width";
        }

        // And the ground should not fall away in front: 61 on the bad seat, at most
        // 37 on any good one.
        constexpr float kSteepDrop = 45.0f;
        if (f.floorNear - f.floorFar >= kSteepDrop) {
            return "the ground falls away in front";
        }
        return nullptr;
    }

    bool IsSmallStatic(float extentX, float extentY, float extentZ) noexcept
    {
        if (extentX <= 0.0f || extentY <= 0.0f || extentZ <= 0.0f) {
            return false;
        }
        // A shield is about 50 across, a sword 90 long and thin. A wall panel, a
        // floor tile or a trim run is longer than this in at least one direction.
        return extentX <= 100.0f && extentY <= 100.0f && extentZ <= 100.0f &&
               std::min({ extentX, extentY, extentZ }) <= 40.0f;
    }

    bool IsThinTallSupport(float extentX, float extentY, float extentZ) noexcept
    {
        const float narrow = std::min(extentX, extentY);
        if (narrow <= 0.0f || extentZ <= 0.0f) {
            return false;  // nothing measured, so nothing to conclude
        }
        // A seat needs something like 24 units of depth under it. A ladder is about
        // 16 deep and two metres tall; the height is what tells it from a kerb.
        return narrow < 24.0f && extentZ > 100.0f && extentZ > narrow * 2.5f;
    }

    bool IsBodyBlockingFormType(std::uint8_t formType) noexcept
    {
        switch (formType) {
        case 24:  // ACTI  activator with a body
        case 28:  // CONT  barrel, crate, sack
        case 39:  // FLOR  harvestable plant
        case 40:  // FURN  furniture
            return true;
        default:
            return IsClutterFormType(formType);
        }
    }

    bool IsWallUnsuitableFormType(std::uint8_t formType) noexcept
    {
        switch (formType) {
        case 24:  // ACTI  weapon rack, lever, door-like activator
        case 28:  // CONT  wardrobe, cupboard, barrel stack
        case 36:  // MSTT  movable prop or ambient effect
        case 40:  // FURN  vanilla furniture
            return true;
        default:
            return IsClutterFormType(formType);
        }
    }

    bool IsSmallFloraObstacle(float extentX, float extentY, float extentZ) noexcept
    {
        if (extentX <= 0.0f || extentY <= 0.0f || extentZ <= 0.0f) {
            return false;
        }
        return extentX <= 100.0f && extentY <= 100.0f && extentZ <= 100.0f;
    }

    bool IsClutterFormType(std::uint8_t formType) noexcept
    {
        // RE::FormType values, in decimal.
        switch (formType) {
        case 26:  // 0x1A Armor
        case 27:  // 0x1B Book
        case 30:  // 0x1E Ingredient
        case 31:  // 0x1F Light - a lantern standing on the surface
        case 32:  // 0x20 Misc - tools, crockery, ingots, the smith's hammer
        case 33:  // 0x21 Apparatus
        case 36:  // 0x24 MovableStatic - the usual loose clutter
        case 41:  // 0x29 Weapon
        case 42:  // 0x2A Ammo
        case 45:  // 0x2D Key
        case 46:  // 0x2E Potion
        case 52:  // 0x34 SoulGem
            return true;
        default:
            // Terrain, buildings, trees, furniture and containers are the world,
            // not something lying on a seat.
            return false;
        }
    }

    bool IsPoorHandrailModel(std::string_view text) noexcept
    {
        static constexpr std::array<std::string_view, 5> kHeaps{
            "firewoodpile", "woodpile", "logpile", "rubblepile", "haypile"
        };
        for (const auto& tok : kHeaps) {
            if (ContainsAsciiCI(text, tok)) {
                return true;
            }
        }
        return false;
    }

    bool IsClutteredSeatModel(std::string_view text) noexcept
    {
        if (text.empty()) {
            return false;
        }
        // Work surfaces whose own model carries the tools: nothing separate to
        // find in the cell, so the surface is named instead. A live test found
        // NPCs sitting on the Whiterun smithy bench, on top of the press.
        static constexpr std::array<std::string_view, 6> kCluttered{
            "blacksmith", "smithbase", "tanningrack", "woodchopblock",
            "alchemytable", "enchantingtable"
        };
        for (const auto token : kCluttered) {
            if (ContainsAsciiCI(text, token)) {
                return true;
            }
        }
        return false;
    }

    bool IsRailUnsuitableFormType(std::uint8_t formType) noexcept
    {
        // 28 = Container. A chest of drawers has a flat top at rail height and
        // empty air behind it, which is exactly what the rail probes look for,
        // so it has to be excluded by what it is rather than by its shape.
        constexpr std::uint8_t kContainer = 28;
        return formType == kContainer;
    }

    std::uint64_t WalkTimeoutForDistance(float dist2D) noexcept
    {
        const float sec = 8.0f + std::max(dist2D, 0.0f) / 60.0f;
        return static_cast<std::uint64_t>(std::clamp(sec, 8.0f, 45.0f) * 1000.0f);
    }

    float AccumulateIdle(float idleSec, float stepDist, float tickSec,
                         float stepThreshold) noexcept
    {
        if (stepDist >= stepThreshold) {
            return 0.0f;
        }
        return idleSec + tickSec;
    }

    PackageClass ClassifyPackageProcedure(std::int32_t procedureType) noexcept
    {
        switch (procedureType) {
        case 0:   // kExploreTravel - walking somewhere of their own accord
        case 1:   // kExploreWander
        case 5:   // kEat
        case 20:  // kExploreNPC
        case 23:  // kDoNothing
        case 24:  // kExploreAcquireGeneric
        case 35:  // kSandbox
            return PackageClass::kSandbox;
        case 11:  // kAlarm
        case 36:  // kPatrol
            return PackageClass::kGuard;
        case 6:   // kFollowWithEscort
        case 8:   // kEscortActor
        case 25:  // kAccompany
            return PackageClass::kFollow;
        default:
            // Everything else is someone busy: dialogue, combat reactions,
            // crafting (kUseItemAt), sleeping, fleeing, mounting.
            return PackageClass::kUnsafe;
        }
    }

    PackageClass ClassifyPackageTemplate(std::uint32_t templateFormID, std::string_view templateEditorID) noexcept
    {
        switch (templateFormID) {
        // Vanilla Skyrim.esm Sandbox / idle-friendly templates
        case 0x0001C254:  // Sandbox
        case 0x000604EE:  // SandboxWorking
        case 0x0006434E:  // SandboxLockOnArrival
        case 0x00068B86:  // SandboxMultiLocation
        case 0x0006C872:  // SandboxAndKeepEyeOn
        case 0x0006C873:  // SandboxWorkingMultiLocation
        case 0x0003EAB8:  // DefaultMasterPackageTemplate
        case 0x00057243:  // DefaultMasterPackageMultiLinkTemplate
        case 0x00059129:  // DefaultMasterPackageMultiLinkNightTemplate
        case 0x0005912A:  // DefaultMasterPackageMultiLinkDayTemplate
        case 0x000654E2:  // DoNothing
        case 0x000503D0:  // HoldPosition
        case 0x00082571:  // StayAtCurrentLocation
        case 0x0002A85F:  // HoldPositionWithTravel512
        case 0x000EE526:  // HoldPositionWithTravel16
        case 0x0010FAAF:  // HoldPositionWithTravel1024
            return PackageClass::kSandbox;

        // Vanilla Guard templates
        case 0x0001C9FF:  // GuardPost
        case 0x0001CA00:  // GuardPatrol
        case 0x0005FAD4:  // SandboxAndGuard
        case 0x000587DC:  // CWPatrolAndGuardContestedHold
        case 0x0006BB16:  // CWFortSoldierMasterTemplate
            return PackageClass::kGuard;

        // Vanilla Follow templates
        case 0x00019B2C:  // Follow
        case 0x00025E6D:  // FollowTo
        case 0x0006F8F0:  // FollowAndKeepDistanceTemplate
        case 0x000750BE:  // FollowPlayer
        case 0x000C5811:  // SingleFileFollow
        case 0x000D530D:  // FollowerPackageTemplate
            return PackageClass::kFollow;

        // Explicit unsafe vanilla templates (scenes, quests, travel, sleep, combat, scripted idles)
        case 0x00016FAA:  // Travel
        case 0x00019717:  // Sleep
        case 0x00019714:  // Eat
        case 0x00019715:  // Sit
        case 0x00017723:  // Patrol
        case 0x0003C1C4:  // ForceGreet
        case 0x00023B73:  // Escort
        case 0x000197F1:  // FleeFrom
        case 0x0001C338:  // UseWeapon
        case 0x0001CCB6:  // Say
        case 0x0001CE0F:  // StartConversation
        case 0x000A9277:  // SitTarget
        case 0x000283F0:  // UseIdleMarker
        case 0x00079ABF:  // CarryAndDropItem
        case 0x000FD814:  // TravelAndUseIdle
            return PackageClass::kUnsafe;

        default:
            break;
        }

        if (templateEditorID.empty()) {
            return PackageClass::kUnsafe;
        }

        static constexpr std::array<std::string_view, 22> kUnsafeTokens{
            "forcegreet", "scene", "flee", "combat", "attack",
            "ambush", "sleep", "escort", "conv", "dialogue",
            "greet", "shout", "dragon", "chop", "mine",
            "work", "patrol", "travel", "eat", "sit",
            "acquire", "carry"
        };
        for (const auto token : kUnsafeTokens) {
            if (ContainsAsciiCI(templateEditorID, token)) {
                return PackageClass::kUnsafe;
            }
        }

        if (ContainsAsciiCI(templateEditorID, "guard")) {
            return PackageClass::kGuard;
        }
        if (ContainsAsciiCI(templateEditorID, "follow")) {
            return PackageClass::kFollow;
        }
        if (ContainsAsciiCI(templateEditorID, "sandbox") ||
            ContainsAsciiCI(templateEditorID, "wander") ||
            ContainsAsciiCI(templateEditorID, "donothing") ||
            ContainsAsciiCI(templateEditorID, "holdposition") ||
            ContainsAsciiCI(templateEditorID, "stayat")) {
            return PackageClass::kSandbox;
        }
        return PackageClass::kUnsafe;
    }

    namespace
    {
        struct KeyAliasEntry
        {
            std::string_view name;
            std::uint32_t    code;
        };

        constexpr std::array<KeyAliasEntry, 20> kKeyAliases{
            KeyAliasEntry{ "f1", 0x3B },
            KeyAliasEntry{ "f2", 0x3C },
            KeyAliasEntry{ "f3", 0x3D },
            KeyAliasEntry{ "f4", 0x3E },
            KeyAliasEntry{ "f5", 0x3F },
            KeyAliasEntry{ "f6", 0x40 },
            KeyAliasEntry{ "f7", 0x41 },
            KeyAliasEntry{ "f8", 0x42 },
            KeyAliasEntry{ "f9", 0x43 },
            KeyAliasEntry{ "f10", 0x44 },
            KeyAliasEntry{ "f11", 0x57 },
            KeyAliasEntry{ "f12", 0x58 },
            KeyAliasEntry{ "insert", 0xD2 },
            KeyAliasEntry{ "home", 0xC7 },
            KeyAliasEntry{ "end", 0xCF },
            KeyAliasEntry{ "pageup", 0xC9 },
            KeyAliasEntry{ "pgup", 0xC9 },
            KeyAliasEntry{ "pagedown", 0xD1 },
            KeyAliasEntry{ "pgdn", 0xD1 },
            KeyAliasEntry{ "pause", 0xC5 }
        };
    }

    std::optional<std::uint32_t> ParseDirectInputKeySpec(std::string_view spec) noexcept
    {
        spec = Trim(spec);
        if (spec.empty()) {
            return std::nullopt;
        }
        for (const auto& entry : kKeyAliases) {
            if (entry.name.size() == spec.size()) {
                bool eq = true;
                for (std::size_t i = 0; i < spec.size(); ++i) {
                    if (std::tolower(static_cast<unsigned char>(spec[i])) !=
                        std::tolower(static_cast<unsigned char>(entry.name[i]))) {
                        eq = false;
                        break;
                    }
                }
                if (eq) {
                    return entry.code;
                }
            }
        }
        std::uint32_t val = 0;
        int base = 10;
        std::string_view digits = spec;
        if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) {
            base = 16;
            digits.remove_prefix(2);
        }
        auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), val, base);
        if (ec == std::errc{} && ptr == digits.data() + digits.size() && val != 0 && val <= 0xFF) {
            return val;
        }
        return std::nullopt;
    }

    std::string FormatDirectInputKeyCode(std::uint32_t code)
    {
        for (const auto& entry : kKeyAliases) {
            if (entry.code == code) {
                std::string out(entry.name);
                for (char& ch : out) {
                    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
                }
                return out;
            }
        }
        return std::format("0x{:X}", code);
    }

    std::uint32_t ResolveEditorHotkeyCode(std::string_view spec) noexcept
    {
        return ParseDirectInputKeySpec(spec).value_or(0x42);  // F8 default
    }

    Settings& Settings::Get()
    {
        static Settings instance;
        return instance;
    }

    SettingsData Settings::GetSnapshot() const
    {
        std::scoped_lock lk(mutex_);
        return data_;
    }

    bool ScanParamsDiffer(const SettingsData& a, const SettingsData& b) noexcept
    {
        return a.enableSit != b.enableSit ||
               a.enableWallLean != b.enableWallLean ||
               a.enableRailLean != b.enableRailLean ||
               a.allowTreeLean != b.allowTreeLean ||
               a.scanRadius != b.scanRadius ||
               a.minSitHeight != b.minSitHeight ||
               a.maxSitHeight != b.maxSitHeight ||
               a.seatZOffset != b.seatZOffset ||
               a.seatEdgeInset != b.seatEdgeInset ||
               a.maxSeatSlopeDeg != b.maxSeatSlopeDeg ||
               a.minHeadroom != b.minHeadroom ||
               a.wallStandOffset != b.wallStandOffset ||
               a.railStandOffset != b.railStandOffset ||
               a.minRailHeight != b.minRailHeight ||
               a.maxRailHeight != b.maxRailHeight ||
               a.maxWallTiltDeg != b.maxWallTiltDeg ||
               a.minPassageClearance != b.minPassageClearance ||
               a.minMarkerSpacing != b.minMarkerSpacing ||
               a.minVanillaMarkerDist != b.minVanillaMarkerDist ||
               a.minDoorDist != b.minDoorDist ||
               a.minFireDist != b.minFireDist ||
               a.requireNavMesh != b.requireNavMesh ||
               a.maxNavMeshDist != b.maxNavMeshDist ||
               a.allowInteriors != b.allowInteriors ||
               a.allowExteriors != b.allowExteriors ||
               a.placementMode != b.placementMode;
    }

    void Settings::Apply(const SettingsData& data)
    {
        SettingsData clamped = data;
        ClampSettings(clamped);
        std::scoped_lock lk(mutex_);
        if (ScanParamsDiffer(data_, clamped)) {
            scanDirty_ = true;
        }
        data_ = clamped;
        version_.fetch_add(1, std::memory_order_release);
    }

    bool Settings::ConsumeScanDirty() noexcept
    {
        std::scoped_lock lk(mutex_);
        const bool dirty = scanDirty_;
        scanDirty_ = false;
        return dirty;
    }

    bool Settings::Load()
    {
        const auto path = IniFilePath();
        std::ifstream in(path, std::ios::binary);
        if (!in) {
#ifndef DSL_UNIT_TEST
            logger::info("[Settings] INI not found at {}, using defaults", path.string());
#endif
            return false;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        auto parsed = ParseIniText(ss.str(), SettingsData{});
        const bool migrated = MigrateSettings(parsed);
        {
            std::scoped_lock lk(mutex_);
            if (ScanParamsDiffer(data_, parsed)) {
                scanDirty_ = true;
            }
            data_ = parsed;
            version_.fetch_add(1, std::memory_order_release);
        }
        if (migrated) {
            // Write the file back so the version key lands and the migration does
            // not run again, leaving the user free to change the value afterwards.
            Save(parsed);
#ifndef DSL_UNIT_TEST
            logger::info("[Settings] Migrated INI to format {} (fDirectorReach now {:.0f})",
                kSettingsFormatVersion, parsed.directorReach);
#endif
        }
#ifndef DSL_UNIT_TEST
        logger::info(
            "[Settings] Loaded {} (enabled={} sit={} wall={} rail={} max={} radius={:.0f} director={})",
            path.string(), parsed.enabled, parsed.enableSit, parsed.enableWallLean,
            parsed.enableRailLean, parsed.maxActiveMarkers, parsed.scanRadius,
            static_cast<int>(parsed.directorMode));
#endif
        return true;
    }

    bool Settings::Save(const SettingsData& data)
    {
        SettingsData clamped = data;
        ClampSettings(clamped);
        const auto path = IniFilePath();
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
#ifndef DSL_UNIT_TEST
            logger::error("[Settings] Failed to write {}", path.string());
#endif
            return false;
        }
        const std::string text = SerializeIniText(clamped);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out.good()) {
#ifndef DSL_UNIT_TEST
            logger::error("[Settings] Error writing {}", path.string());
#endif
            return false;
        }
        {
            std::scoped_lock lk(mutex_);
            if (ScanParamsDiffer(data_, clamped)) {
                scanDirty_ = true;
            }
            data_ = clamped;
            version_.fetch_add(1, std::memory_order_release);
        }
#ifndef DSL_UNIT_TEST
        logger::info("[Settings] Saved {}", path.string());
#endif
        return true;
    }
}
