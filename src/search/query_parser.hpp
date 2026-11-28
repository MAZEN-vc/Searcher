#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace searcher {

enum class TypeFilter {
    All,
    Folders,
    Files
};

struct QueryTerm {
    std::string raw;
    std::string lower;
    bool isQuoted = false;
    bool hasWildcard = false;
    bool isPathQuery = false;
};

struct ParsedQuery {
    std::vector<QueryTerm> terms;
    std::vector<std::string> negatedTerms;
    TypeFilter typeFilter = TypeFilter::All;
    bool excludeFolders = false;
    bool excludeFiles = false;
    std::vector<std::string> extensions;
    std::vector<uint16_t> extHashes;
    std::vector<std::string> excludedExtensions;
    std::vector<uint16_t> excludedExtHashes;
    std::vector<std::string> pathFilters;
    std::vector<std::string> excludedPathFilters;
    std::string driveFilter;
    std::vector<std::string> excludedDrives;
    std::optional<int64_t> minSize;
    std::optional<int64_t> maxSize;
    std::optional<uint64_t> minModified;
    std::optional<uint64_t> maxModified;

    bool isEmpty() const;
};

ParsedQuery parseQuery(std::string_view input);

}  // namespace searcher
