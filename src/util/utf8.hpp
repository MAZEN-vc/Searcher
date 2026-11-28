#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace searcher {

// Convert UTF-16 wide string to UTF-8.
std::string wideToUtf8(std::wstring_view wide);

// Convert UTF-8 string to UTF-16 wide string.
std::wstring utf8ToWide(std::string_view utf8);

// Lowercase UTF-8 string (fast ASCII path, Win32 LCMapStringEx invariant fallback for non-ASCII).
std::string toLowerUtf8(std::string_view utf8);

// Decode percent-encoded (%XX) UTF-8 URL components.
std::string urlDecode(std::string_view encoded);

// FNV-1a 32-bit hash folded to uint16_t over lowercase extension (without leading dot).
// Returns 0 when empty; returns >= 1 for non-empty extensions.
uint16_t hashExtLower(std::string_view extLower);

} // namespace searcher
