#include "util/utf8.hpp"

#include <windows.h>

namespace searcher {

std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int srcLen = static_cast<int>(wide.size());
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLen, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLen, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int srcLen = static_cast<int>(utf8.size());
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, out.data(), needed);
    return out;
}

std::string toLowerUtf8(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }

    bool allAscii = true;
    for (unsigned char c : utf8) {
        if (c >= 0x80) {
            allAscii = false;
            break;
        }
    }

    if (allAscii) {
        std::string out(utf8);
        for (char& ch : out) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch + ('a' - 'A'));
            }
        }
        return out;
    }

    std::wstring wide = utf8ToWide(utf8);
    if (wide.empty()) {
        return std::string(utf8);
    }

    const int srcLen = static_cast<int>(wide.size());
    const int needed = LCMapStringEx(
        LOCALE_NAME_INVARIANT,
        LCMAP_LOWERCASE,
        wide.data(),
        srcLen,
        nullptr,
        0,
        nullptr,
        nullptr,
        0
    );
    if (needed <= 0) {
        return std::string(utf8);
    }

    std::wstring lowerWide(static_cast<size_t>(needed), L'\0');
    LCMapStringEx(
        LOCALE_NAME_INVARIANT,
        LCMAP_LOWERCASE,
        wide.data(),
        srcLen,
        lowerWide.data(),
        needed,
        nullptr,
        nullptr,
        0
    );
    return wideToUtf8(lowerWide);
}

std::string urlDecode(std::string_view encoded) {
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };

    std::string out;
    out.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.size()) {
            const int hi = hexVal(encoded[i + 1]);
            const int lo = hexVal(encoded[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(encoded[i]);
    }
    return out;
}

uint16_t hashExtLower(std::string_view extLower) {
    if (extLower.empty()) {
        return 0;
    }
    uint32_t h = 2166136261u;
    for (unsigned char c : extLower) {
        h ^= c;
        h *= 16777619u;
    }
    const uint16_t folded = static_cast<uint16_t>((h >> 16) ^ (h & 0xFFFFu));
    return folded == 0 ? 1 : folded;
}

} // namespace searcher
