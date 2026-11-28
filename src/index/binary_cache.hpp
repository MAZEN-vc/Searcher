#pragma once

#include "config/settings.hpp"
#include "index/file_index.hpp"

#include <cstdint>
#include <string>

namespace searcher {

uint64_t computeIndexSettingsFingerprint(const AppSettings& settings);

bool saveIndexCache(
    const FileIndex& index,
    const AppSettings& settings,
    const std::wstring& path = L""
);

bool loadIndexCache(
    FileIndex& index,
    const AppSettings& settings,
    const std::wstring& path = L""
);

} // namespace searcher
