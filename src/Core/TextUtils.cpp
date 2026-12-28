#include "Core/TextUtils.h"

#include <cstdint>

#ifndef DSL_UNIT_TEST
#    include <Windows.h>
#endif

namespace DynamicSitAndLean
{
    namespace
    {
        // Length of the UTF-8 sequence a lead byte starts, or 0 if it starts none.
        int SequenceLength(unsigned char c) noexcept
        {
            if (c < 0x80) { return 1; }
            if ((c & 0xE0) == 0xC0) { return 2; }
            if ((c & 0xF0) == 0xE0) { return 3; }
            if ((c & 0xF8) == 0xF0) { return 4; }
            return 0;  // a continuation byte or 0xFE/0xFF: never starts a sequence
        }

        bool IsContinuation(unsigned char c) noexcept
        {
            return (c & 0xC0) == 0x80;
        }
    }

    bool IsValidUtf8(std::string_view text) noexcept
    {
        std::size_t i = 0;
        while (i < text.size()) {
            const auto lead = static_cast<unsigned char>(text[i]);
            const int len = SequenceLength(lead);
            if (len == 0 || i + static_cast<std::size_t>(len) > text.size()) {
                return false;
            }
            for (int k = 1; k < len; ++k) {
                if (!IsContinuation(static_cast<unsigned char>(text[i + static_cast<std::size_t>(k)]))) {
                    return false;
                }
            }
            // Overlong forms and surrogates are ill-formed too, and a serialiser that
            // rejects them would still throw, so they are not called valid here.
            if (len == 2 && lead < 0xC2) {
                return false;
            }
            if (len == 3 && lead == 0xE0 &&
                static_cast<unsigned char>(text[i + 1]) < 0xA0) {
                return false;
            }
            if (len == 3 && lead == 0xED &&
                static_cast<unsigned char>(text[i + 1]) >= 0xA0) {
                return false;  // UTF-16 surrogate half
            }
            if (len == 4 && (lead > 0xF4 ||
                (lead == 0xF0 && static_cast<unsigned char>(text[i + 1]) < 0x90) ||
                (lead == 0xF4 && static_cast<unsigned char>(text[i + 1]) >= 0x90))) {
                return false;
            }
            i += static_cast<std::size_t>(len);
        }
        return true;
    }

    std::string SanitizeUtf8(std::string_view text)
    {
        std::string out;
        out.reserve(text.size());
        std::size_t i = 0;
        while (i < text.size()) {
            const auto lead = static_cast<unsigned char>(text[i]);
            const int len = SequenceLength(lead);
            bool ok = (len > 0) && (i + static_cast<std::size_t>(len) <= text.size());
            if (ok) {
                for (int k = 1; k < len; ++k) {
                    if (!IsContinuation(static_cast<unsigned char>(text[i + static_cast<std::size_t>(k)]))) {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok && IsValidUtf8(text.substr(i, static_cast<std::size_t>(len)))) {
                out.append(text.substr(i, static_cast<std::size_t>(len)));
                i += static_cast<std::size_t>(len);
            } else {
                out.push_back('?');
                ++i;
            }
        }
        return out;
    }

    std::string GameTextToUtf8(std::string_view text)
    {
        if (text.empty() || IsValidUtf8(text)) {
            return std::string{ text };
        }
#ifndef DSL_UNIT_TEST
        // Read it as the game's own code page. CP_ACP is what Skyrim's non-Unicode
        // strings are in, which on a Russian install is Windows-1251.
        const int wideLen = ::MultiByteToWideChar(
            CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
        if (wideLen > 0) {
            std::wstring wide(static_cast<std::size_t>(wideLen), L'\0');
            if (::MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()),
                                      wide.data(), wideLen) == wideLen) {
                const int utf8Len = ::WideCharToMultiByte(
                    CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
                if (utf8Len > 0) {
                    std::string out(static_cast<std::size_t>(utf8Len), '\0');
                    if (::WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen,
                                              out.data(), utf8Len, nullptr, nullptr) == utf8Len) {
                        return out;
                    }
                }
            }
        }
#endif
        return SanitizeUtf8(text);
    }
}
