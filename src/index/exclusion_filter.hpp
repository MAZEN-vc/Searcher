#pragma once

#include "config/settings.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace searcher {

struct TransparentStringHash {
    using is_transparent = void;

    size_t operator()(std::string_view sv) const noexcept {
        return std::hash<std::string_view>{}(sv);
    }
    size_t operator()(const std::string& s) const noexcept {
        return std::hash<std::string_view>{}(s);
    }
};

class ExclusionFilter {
public:
    ExclusionFilter() = default;
    explicit ExclusionFilter(const AppSettings& settings);

    void update(const AppSettings& settings);

    bool isExcludedDirName(std::string_view lowerDirName) const;
    bool isExcludedPath(std::string_view lowerFullPath) const;
    bool isVolumeOrExtraRoot(std::string_view lowerFullPath) const;

    bool shouldExclude(std::string_view lowerFullPath, std::string_view lowerName, bool isDir) const;

private:
    static std::string normalizeLowerPath(std::string_view path);

    std::unordered_set<std::string, TransparentStringHash, std::equal_to<>> excludedDirNames_;
    std::vector<std::string> excludedPaths_;
    std::vector<std::string> rootPaths_;
};

} // namespace searcher
