#pragma once

#include "search/query_parser.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace searcher {

struct MatchSpan {
    uint16_t start = 0;
    uint16_t len = 0;
};

struct MatchResult {
    bool matched = false;
    int score = 0;
    std::vector<MatchSpan> spans;
};

struct PreparedTerm {
    const QueryTerm* term = nullptr;
    uint64_t asciiMask = 0;
    bool isAsciiOnly = true;
    bool hasCompoundSep = false;
    std::vector<uint32_t> queryCps;
};

struct FuzzyCpInfo {
    uint32_t cp = 0;
    size_t byteStart = 0;
    size_t byteEnd = 0;
    bool isBoundary = false;
    bool endsAtBoundary = false;
};

struct FuzzyScratch {
    std::vector<FuzzyCpInfo> nameCps;
    std::vector<FuzzyCpInfo> strippedCps;
    std::vector<int> prev;
    std::vector<int> curr;
    std::vector<int16_t> parent;
    std::vector<size_t> matchedIndices;
};

void coalesceSpans(std::vector<MatchSpan>& spans);

bool wildcardMatch(std::string_view text, std::string_view pattern);

MatchResult matchName(std::string_view lowerName,
                      std::string_view origName,
                      const QueryTerm& term,
                      bool fuzzyEnabled);

PreparedTerm prepareTerm(const QueryTerm& term);

int matchNameDirectScore(std::string_view lowerName,
                         std::string_view origName,
                         const PreparedTerm& pt) noexcept;

int matchNameFuzzyScore(std::string_view lowerName,
                        std::string_view origName,
                        const PreparedTerm& pt,
                        FuzzyScratch& scratch);

}  // namespace searcher
