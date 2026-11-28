#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct IWICImagingFactory;

namespace searcher {

using IconPngPtr = std::shared_ptr<const std::vector<uint8_t>>;

class IconCache {
public:
    explicit IconCache(size_t maxUniqueEntries = 512);

    IconPngPtr tryGetCachedIconPng(
        const std::wstring& fullPath,
        const std::string& extLower,
        bool isDir,
        bool large);

    IconPngPtr getIconPng(
        const std::wstring& fullPath,
        const std::string& extLower,
        bool isDir,
        bool large,
        IWICImagingFactory* wicFactory = nullptr);

    void clear();

private:
    struct LruEntry {
        std::wstring key;
        IconPngPtr png;
    };

    size_t maxUniqueEntries_ = 512;
    std::mutex mutex_;
    std::unordered_map<std::string, IconPngPtr> extCache_;
    std::list<LruEntry> lruList_;
    std::unordered_map<std::wstring, std::list<LruEntry>::iterator> lruMap_;
};

}  // namespace searcher
