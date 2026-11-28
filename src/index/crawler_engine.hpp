#pragma once

#include "index/exclusion_filter.hpp"
#include "index/file_index.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace searcher {

class CrawlerEngine {
public:
    static bool crawlVolume(
        FileIndex& index,
        uint16_t volumeIdx,
        const std::wstring& rootWidePath,
        const ExclusionFilter& filter,
        std::atomic<bool>& cancelFlag,
        std::function<void(size_t discoveredCount)> progressCb = nullptr
    );

    static bool crawlSubtree(
        FileIndex& index,
        uint16_t volumeIdx,
        uint32_t parentDirId,
        const std::wstring& dirWidePath,
        const ExclusionFilter& filter,
        std::atomic<bool>& cancelFlag,
        HANDLE stopEvent = nullptr,
        bool populateFrn = false
    );
};

} // namespace searcher
