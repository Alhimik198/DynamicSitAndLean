#include "World/PresetData.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace DynamicSitAndLean
{
    namespace
    {
        constexpr int kPresetFormatVersion = 1;

        bool Near(float a, float b, float eps) noexcept
        {
            return std::fabs(a - b) <= eps;
        }

        std::string_view TrimAscii(std::string_view s) noexcept
        {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
                s.remove_prefix(1);
            }
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
                s.remove_suffix(1);
            }
            return s;
        }

        bool IEqualsAscii(std::string_view a, std::string_view b) noexcept
        {
            if (a.size() != b.size()) {
                return false;
            }
            for (std::size_t i = 0; i < a.size(); ++i) {
                if (std::tolower(static_cast<unsigned char>(a[i])) !=
                    std::tolower(static_cast<unsigned char>(b[i]))) {
                    return false;
                }
            }
            return true;
        }
    }

    std::string PresetEntry::LocationKey() const
    {
        if (IsInterior()) {
            return cellSpec;
        }
        return std::format("{}@{},{}", worldSpec, cellX, cellY);
    }

    bool PresetEntry::SamePose(const PresetEntry& o) const noexcept
    {
        const float dyaw = std::fabs(std::remainder(yawDeg - o.yawDeg, 360.0f));
        return kind == o.kind &&
               cellSpec == o.cellSpec &&
               worldSpec == o.worldSpec &&
               cellX == o.cellX &&
               cellY == o.cellY &&
               Near(posX, o.posX, 0.05f) &&
               Near(posY, o.posY, 0.05f) &&
               Near(posZ, o.posZ, 0.05f) &&
               Near(floorZ, o.floorZ, 0.05f) &&
               dyaw <= 0.05f &&
               label == o.label;
    }

    const char* MarkerKindToJsonString(MarkerKind k) noexcept
    {
        switch (k) {
        case MarkerKind::kSit: return "sit";
        case MarkerKind::kWallLean: return "wall";
        case MarkerKind::kRailLean: return "rail";
        }
        return "sit";
    }

    std::optional<MarkerKind> MarkerKindFromJsonString(std::string_view s) noexcept
    {
        s = TrimAscii(s);
        if (IEqualsAscii(s, "sit")) return MarkerKind::kSit;
        if (IEqualsAscii(s, "wall") || IEqualsAscii(s, "walllean")) return MarkerKind::kWallLean;
        if (IEqualsAscii(s, "rail") || IEqualsAscii(s, "raillean")) return MarkerKind::kRailLean;
        return std::nullopt;
    }

    std::string SanitizePresetFileStem(std::string_view raw)
    {
        std::string out;
        out.reserve(std::min<std::size_t>(raw.size(), 64));
        bool lastUnderscore = false;
        for (unsigned char c : raw) {
            if (out.size() >= 64) {
                break;
            }
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_') {
                out.push_back(static_cast<char>(c));
                lastUnderscore = (c == '_');
            } else if (c == ' ' || c == '.' || c == '~' || c == '@' || c == ',') {
                if (!out.empty() && !lastUnderscore) {
                    out.push_back('_');
                    lastUnderscore = true;
                }
            }
        }
        while (!out.empty() && (out.back() == '_' || out.back() == '-')) {
            out.pop_back();
        }
        if (out.empty()) {
            return "preset";
        }
        return out;
    }

    std::string BuildDefaultPresetFileStem(
        std::string_view locationName,
        std::string_view cellSpec,
        std::string_view worldSpec,
        std::int32_t cellX,
        std::int32_t cellY)
    {
        const std::string namePart = SanitizePresetFileStem(locationName);
        if (!cellSpec.empty() && worldSpec.empty()) {
            const std::string idPart = SanitizePresetFileStem(cellSpec);
            if (!namePart.empty() && namePart != "preset") {
                return SanitizePresetFileStem(std::format("{}_{}", namePart, idPart));
            }
            return idPart;
        }
        const std::string worldPart = SanitizePresetFileStem(worldSpec);
        if (!namePart.empty() && namePart != "preset") {
            return SanitizePresetFileStem(std::format("{}_{}_{}_{}", namePart, worldPart, cellX, cellY));
        }
        return SanitizePresetFileStem(std::format("{}_{}_{}", worldPart, cellX, cellY));
    }

    std::optional<std::pair<std::uint32_t, std::string>> SplitFormSpec(std::string_view spec)
    {
        spec = TrimAscii(spec);
        const auto tilde = spec.find('~');
        if (tilde == std::string_view::npos) {
            return std::nullopt;
        }
        std::string_view idPart = TrimAscii(spec.substr(0, tilde));
        std::string_view modPart = TrimAscii(spec.substr(tilde + 1));
        if (idPart.empty() || modPart.empty()) {
            return std::nullopt;
        }
        if (idPart.size() > 2 && idPart[0] == '0' && (idPart[1] == 'x' || idPart[1] == 'X')) {
            idPart.remove_prefix(2);
        }
        if (idPart.empty() || idPart.size() > 8) {
            return std::nullopt;
        }
        std::uint32_t localID = 0;
        for (char ch : idPart) {
            std::uint32_t digit = 0;
            if (ch >= '0' && ch <= '9') {
                digit = static_cast<std::uint32_t>(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                digit = static_cast<std::uint32_t>(ch - 'a' + 10);
            } else if (ch >= 'A' && ch <= 'F') {
                digit = static_cast<std::uint32_t>(ch - 'A' + 10);
            } else {
                return std::nullopt;
            }
            localID = (localID << 4) | digit;
        }
        return std::make_pair(localID, std::string(modPart));
    }

    std::string SerializePresetFileJson(
        std::string_view locationName,
        const std::vector<PresetEntry>& entries)
    {
        nlohmann::json root;
        root["version"] = kPresetFormatVersion;
        if (!locationName.empty()) {
            root["location"] = std::string(locationName);
        }
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& e : entries) {
            nlohmann::json o;
            o["id"] = e.id;
            o["kind"] = MarkerKindToJsonString(e.kind);
            if (e.IsInterior()) {
                o["cell"] = e.cellSpec;
            } else {
                o["world"] = e.worldSpec;
                o["grid"] = nlohmann::json::array({ e.cellX, e.cellY });
            }
            o["pos"] = nlohmann::json::array({ e.posX, e.posY, e.posZ });
            o["yawDeg"] = e.yawDeg;
            o["floorZ"] = e.floorZ;
            if (!e.label.empty()) {
                o["label"] = e.label;
            }
            if (!e.locationName.empty()) {
                o["location"] = e.locationName;
            }
            if (e.adopted) {
                o["adopted"] = true;
            }
            arr.push_back(std::move(o));
        }
        root["markers"] = std::move(arr);
        return root.dump(2);
    }

    bool ParsePresetFileJson(
        std::string_view jsonText,
        std::string_view sourceStem,
        std::vector<PresetEntry>& outEntries,
        std::string* outError)
    {
        try {
            const auto root = nlohmann::json::parse(jsonText.begin(), jsonText.end());
            if (!root.is_object()) {
                if (outError) *outError = "Preset JSON root must be an object";
                return false;
            }
            const std::string fileLocation = root.value("location", std::string{});
            const auto itMarkers = root.find("markers");
            if (itMarkers == root.end() || !itMarkers->is_array()) {
                if (outError) *outError = "Preset JSON missing 'markers' array";
                return false;
            }

            std::vector<PresetEntry> parsed;
            parsed.reserve(itMarkers->size());
            for (const auto& o : *itMarkers) {
                if (!o.is_object()) {
                    continue;
                }
                PresetEntry e{};
                e.id = o.value("id", std::string{});
                const auto kindOpt = MarkerKindFromJsonString(o.value("kind", std::string("sit")));
                if (!kindOpt.has_value()) {
                    continue;
                }
                e.kind = *kindOpt;
                e.cellSpec = o.value("cell", std::string{});
                e.worldSpec = o.value("world", std::string{});
                if (e.id.empty() || (e.cellSpec.empty() == e.worldSpec.empty())) {
                    continue;
                }
                if (!e.worldSpec.empty()) {
                    const auto itGrid = o.find("grid");
                    if (itGrid == o.end() || !itGrid->is_array() || itGrid->size() != 2 ||
                        !(*itGrid)[0].is_number_integer() || !(*itGrid)[1].is_number_integer()) {
                        continue;
                    }
                    e.cellX = (*itGrid)[0].get<std::int32_t>();
                    e.cellY = (*itGrid)[1].get<std::int32_t>();
                }
                const auto itPos = o.find("pos");
                if (itPos == o.end() || !itPos->is_array() || itPos->size() != 3 ||
                    !(*itPos)[0].is_number() || !(*itPos)[1].is_number() || !(*itPos)[2].is_number()) {
                    continue;
                }
                e.posX = (*itPos)[0].get<float>();
                e.posY = (*itPos)[1].get<float>();
                e.posZ = (*itPos)[2].get<float>();
                e.yawDeg = o.value("yawDeg", 0.0f);
                e.floorZ = o.value("floorZ", e.posZ);
                if (!std::isfinite(e.posX) || !std::isfinite(e.posY) || !std::isfinite(e.posZ) ||
                    !std::isfinite(e.yawDeg) || !std::isfinite(e.floorZ)) {
                    continue;
                }
                e.label = o.value("label", std::string{});
                e.locationName = o.value("location", fileLocation);
                e.adopted = o.value("adopted", false);
                e.sourceFile = std::string(sourceStem);
                parsed.push_back(std::move(e));
            }
            outEntries = std::move(parsed);
            return true;
        } catch (const std::exception& ex) {
            if (outError) *outError = ex.what();
            return false;
        }
    }
}
