#pragma once

#include "Core/Settings.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DynamicSitAndLean
{
    struct PresetEntry
    {
        std::string  id;
        MarkerKind   kind{ MarkerKind::kSit };
        std::string  cellSpec;    // interior: "0x01605E~Skyrim.esm"
        std::string  worldSpec;   // exterior: "0x00003C~Skyrim.esm"
        std::int32_t cellX{ 0 };
        std::int32_t cellY{ 0 };
        float        posX{ 0.0f };
        float        posY{ 0.0f };
        float        posZ{ 0.0f };
        float        yawDeg{ 0.0f };
        float        floorZ{ 0.0f };
        std::string  label;
        std::string  locationName;
        std::string  sourceFile;  // JSON file stem without extension

        // True when this entry was adopted from a single auto-generated marker by
        // clicking it, rather than authored as part of a hand-made cell layout.
        // Kept for save compatibility and for telling the user where an entry came from.
        bool         adopted{ false };

        // Runtime-resolved FormIDs (not serialized)
        std::uint32_t cellID{ 0 };
        std::uint32_t worldID{ 0 };

        [[nodiscard]] bool IsInterior() const noexcept
        {
            return !cellSpec.empty() && worldSpec.empty();
        }

        [[nodiscard]] std::string LocationKey() const;
        [[nodiscard]] bool SamePose(const PresetEntry& o) const noexcept;
    };

    const char* MarkerKindToJsonString(MarkerKind k) noexcept;
    std::optional<MarkerKind> MarkerKindFromJsonString(std::string_view s) noexcept;

    std::string SanitizePresetFileStem(std::string_view raw);
    std::string BuildDefaultPresetFileStem(
        std::string_view locationName,
        std::string_view cellSpec,
        std::string_view worldSpec,
        std::int32_t cellX,
        std::int32_t cellY);

    std::optional<std::pair<std::uint32_t, std::string>> SplitFormSpec(std::string_view spec);

    std::string SerializePresetFileJson(
        std::string_view locationName,
        const std::vector<PresetEntry>& entries);

    bool ParsePresetFileJson(
        std::string_view jsonText,
        std::string_view sourceStem,
        std::vector<PresetEntry>& outEntries,
        std::string* outError = nullptr);
}
