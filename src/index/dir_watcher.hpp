#pragma once

#include "index/exclusion_filter.hpp"
#include "index/file_index.hpp"

#include <cstdint>
#include <functional>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace searcher {

class DirWatcher {
public:
    static void watchDirectory(
        FileIndex& index,
        uint16_t volumeIdx,
        const std::wstring& rootWidePath,
        const ExclusionFilter& filter,
        HANDLE stopEvent,
        std::function<void()> onOverflow = nullptr
    );
};

} // namespace searcher
