#pragma once

#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace searcher {

struct FrecencyEntry {
    double score = 0.0;
    uint64_t lastAccess = 0; // Unix epoch seconds
    uint32_t count = 0;
};

class FrecencyStore {
public:
    static std::wstring defaultFilePath();

    bool load(const std::wstring& path = L"");
    bool save(const std::wstring& path = L"") const;

    void recordAccess(std::string_view pathUtf8);
    int getBoost(std::string_view pathUtf8) const;
    std::vector<std::pair<std::string, int>> snapshotBoosts() const;
    void clear();
    size_t size() const;
    uint64_t version() const noexcept;

private:
    static uint64_t nowUnixSeconds();
    static double decayedScore(const FrecencyEntry& entry, uint64_t nowSec);

    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, FrecencyEntry> entries_;
    std::atomic<uint64_t> version_{0};
};

} // namespace searcher
