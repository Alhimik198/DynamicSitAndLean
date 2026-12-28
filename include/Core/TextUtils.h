#pragma once

#include <string>
#include <string_view>

namespace DynamicSitAndLean
{
    // Text that came from the game: display names of actors and references.
    //
    // Skyrim hands these out in the single-byte code page of its own localisation,
    // not in UTF-8. On a Russian install an NPC name is Windows-1251 bytes, and
    // nlohmann::json refuses to serialise those: it threw
    // "[json.exception.type_error.316] invalid UTF-8 byte at index 28" from inside
    // the telemetry dump and took the game down with it. Index 28 of
    // "no free marker in reach: '<name>'" is the fourth letter of the name.
    //
    // So every game-provided string is brought into UTF-8 before it is stored.

    // Pure, and the reason this lives in its own file: it can be tested without a game.
    [[nodiscard]] bool IsValidUtf8(std::string_view text) noexcept;

    // Replaces every byte that is not part of a well-formed UTF-8 sequence with '?'.
    // The fallback when the text is in no code page we can identify.
    [[nodiscard]] std::string SanitizeUtf8(std::string_view text);

    // Already valid UTF-8 is returned unchanged. Otherwise it is read as the game's
    // own code page and converted, and if even that fails, sanitised.
    [[nodiscard]] std::string GameTextToUtf8(std::string_view text);
}
