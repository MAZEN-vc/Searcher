#include "index/exclusion_filter.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

namespace searcher {

std::string ExclusionFilter::normalizeLowerPath(std::string_view path) {
    std::string s = toLowerUtf8(path);
    for (char& c : s) {
        if (c == '/') c = '\\';
    }
    if (s.size() == 2 && s[1] == ':') {
        s.push_back('\\');
        return s;
    }
    while (s.size() > 3 && s.back() == '\\') {
        s.pop_back();
    }
    return s;
}

ExclusionFilter::ExclusionFilter(const AppSettings& settings) {
    update(settings);
}

void ExclusionFilter::update(const AppSettings& settings) {
    excludedDirNames_.clear();
    excludedPaths_.clear();
    rootPaths_.clear();

    for (const auto& name : settings.excludedDirNames) {
        if (!name.empty()) {
            excludedDirNames_.insert(toLowerUtf8(name));
        }
    }
    static constexpr const char* kBuiltinExcludedDirs[] = {
        "$recycle.bin",
        "system volume information",
        "$winreagent",
        "config.msi",
        "ebwebview",
        "gpucache",
        "code cache",
        "dawncache",
        "crashpad",
        "__pycache__",
        "cache_data",
        "cacheddata",
        "shadercache",
        "grshadercache",
        "graphite_dawn_cache",
        "component_crx_cache",
        "service worker",
        "blob_storage",
        "indexeddb",
        "local storage",
        "session storage",
        "webstorage",
        "crashdumps",
        "inetcache",
        "cryptneturlcache",
    };
    for (const char* builtIn : kBuiltinExcludedDirs) {
        excludedDirNames_.insert(builtIn);
    }
    if (settings.excludeNodeModules) {
        excludedDirNames_.insert("node_modules");
    }
    if (settings.excludeGitDirs) {
        excludedDirNames_.insert(".git");
    }

    for (const auto& p : settings.excludedPaths) {
        std::string norm = normalizeLowerPath(p);
        if (!norm.empty()) {
            excludedPaths_.push_back(std::move(norm));
        }
    }
    // Never watch or re-index Searcher's own cache/WebView2 data directory
    const std::string selfDataDir = normalizeLowerPath(wideToUtf8(getDataDir()));
    if (!selfDataDir.empty()) {
        excludedPaths_.push_back(selfDataDir);
    }

    for (const auto& d : settings.indexedDrives) {
        if (d.empty()) continue;
        std::string norm = normalizeLowerPath(d);
        if (!norm.empty()) {
            rootPaths_.push_back(std::move(norm));
        }
    }
    for (const auto& folder : settings.extraFolders) {
        std::string norm = normalizeLowerPath(folder);
        if (!norm.empty()) {
            rootPaths_.push_back(std::move(norm));
        }
    }
}

bool ExclusionFilter::isExcludedDirName(std::string_view lowerDirName) const {
    if (lowerDirName.empty()) {
        return false;
    }
    return excludedDirNames_.find(lowerDirName) != excludedDirNames_.end();
}

bool ExclusionFilter::isExcludedPath(std::string_view lowerFullPath) const {
    if (lowerFullPath.empty() || excludedPaths_.empty()) {
        return false;
    }
    std::string_view target = lowerFullPath;
    while (target.size() > 3 && (target.back() == '\\' || target.back() == '/')) {
        target.remove_suffix(1);
    }

    for (const auto& ex : excludedPaths_) {
        if (target == ex) {
            return true;
        }
        if (ex.size() < target.size() && target.starts_with(ex)) {
            if (ex.back() == '\\' || target[ex.size()] == '\\') {
                return true;
            }
        }
    }
    return false;
}

bool ExclusionFilter::isVolumeOrExtraRoot(std::string_view lowerFullPath) const {
    if (lowerFullPath.empty()) {
        return false;
    }
    std::string_view target = lowerFullPath;
    while (target.size() > 3 && (target.back() == '\\' || target.back() == '/')) {
        target.remove_suffix(1);
    }
    for (const auto& root : rootPaths_) {
        if (target == root) {
            return true;
        }
    }
    return false;
}

bool ExclusionFilter::shouldExclude(
    std::string_view lowerFullPath,
    std::string_view lowerName,
    bool isDir
) const {
    if (isDir && isExcludedDirName(lowerName)) {
        return true;
    }
    return isExcludedPath(lowerFullPath);
}

} // namespace searcher
