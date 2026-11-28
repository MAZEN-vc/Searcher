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

enum class NtfsEnumStatus {
    Ok,
    AccessDenied,
    NotSupported,
    Cancelled,
    Error
};

class NtfsEngine {
public:
    static bool canAccessUsnJournal(std::string_view driveLetter);

    static NtfsEnumStatus enumerateVolume(
        FileIndex& index,
        uint16_t volumeIdx,
        std::string_view driveLetter,
        const ExclusionFilter& filter,
        std::atomic<bool>& cancelFlag,
        std::function<void(size_t discoveredCount)> progressCb = nullptr
    );

    static bool verifyJournalContinuity(
        std::string_view driveLetter,
        uint64_t expectedJournalId,
        int64_t expectedNextUsn
    );

    // Blocks watching USN journal changes until stopEvent is signaled or an error/gap occurs.
    // Calls onJournalGap() if ERROR_JOURNAL_ENTRY_DELETED or ERROR_JOURNAL_NOT_ACTIVE occurs.
    static void watchVolume(
        FileIndex& index,
        uint16_t volumeIdx,
        std::string_view driveLetter,
        const ExclusionFilter& filter,
        HANDLE stopEvent,
        std::function<void()> onJournalGap = nullptr
    );
};

} // namespace searcher
