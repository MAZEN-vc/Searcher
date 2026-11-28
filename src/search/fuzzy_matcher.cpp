#include "search/fuzzy_matcher.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

namespace searcher {

namespace {

constexpr bool isUtf8Cont(unsigned char c) noexcept {
    return (c & 0xC0U) == 0x80U;
}

uint32_t nextUtf8Codepoint(std::string_view sv, size_t& pos) noexcept {
    const size_t n = sv.size();
    if (pos >= n) {
        return 0;
    }
    const unsigned char b0 = static_cast<unsigned char>(sv[pos]);
    if (b0 < 0x80U) {
        ++pos;
        return b0;
    }
    if ((b0 & 0xE0U) == 0xC0U && pos + 1 < n) {
        const unsigned char b1 = static_cast<unsigned char>(sv[pos + 1]);
        if (isUtf8Cont(b1)) {
            pos += 2;
            return ((static_cast<uint32_t>(b0 & 0x1FU)) << 6) |
                   static_cast<uint32_t>(b1 & 0x3FU);
        }
    } else if ((b0 & 0xF0U) == 0xE0U && pos + 2 < n) {
        const unsigned char b1 = static_cast<unsigned char>(sv[pos + 1]);
        const unsigned char b2 = static_cast<unsigned char>(sv[pos + 2]);
        if (isUtf8Cont(b1) && isUtf8Cont(b2)) {
            pos += 3;
            return ((static_cast<uint32_t>(b0 & 0x0FU)) << 12) |
                   ((static_cast<uint32_t>(b1 & 0x3FU)) << 6) |
                   static_cast<uint32_t>(b2 & 0x3FU);
        }
    } else if ((b0 & 0xF8U) == 0xF0U && pos + 3 < n) {
        const unsigned char b1 = static_cast<unsigned char>(sv[pos + 1]);
        const unsigned char b2 = static_cast<unsigned char>(sv[pos + 2]);
        const unsigned char b3 = static_cast<unsigned char>(sv[pos + 3]);
        if (isUtf8Cont(b1) && isUtf8Cont(b2) && isUtf8Cont(b3)) {
            pos += 4;
            return ((static_cast<uint32_t>(b0 & 0x07U)) << 18) |
                   ((static_cast<uint32_t>(b1 & 0x3FU)) << 12) |
                   ((static_cast<uint32_t>(b2 & 0x3FU)) << 6) |
                   static_cast<uint32_t>(b3 & 0x3FU);
        }
    }
    ++pos;
    return static_cast<uint32_t>(b0);
}

bool isSeparatorChar(unsigned char c) noexcept {
    switch (c) {
        case ' ':
        case '_':
        case '-':
        case '.':
        case '/':
        case '\\':
        case '(':
        case ')':
        case '[':
        case ']':
        case '{':
        case '}':
        case ',':
        case ';':
        case ':':
            return true;
        default:
            return false;
    }
}

bool isWordBoundaryAt(std::string_view lowerName, std::string_view origName, size_t bytePos) noexcept {
    if (bytePos == 0) {
        return true;
    }
    const unsigned char prevLower = static_cast<unsigned char>(lowerName[bytePos - 1]);
    if (isSeparatorChar(prevLower)) {
        return true;
    }
    if (lowerName.size() == origName.size() && bytePos < origName.size()) {
        const unsigned char prevOrig = static_cast<unsigned char>(origName[bytePos - 1]);
        const unsigned char currOrig = static_cast<unsigned char>(origName[bytePos]);
        const bool prevLowerAlpha = (prevOrig >= 'a' && prevOrig <= 'z');
        const bool currUpperAlpha = (currOrig >= 'A' && currOrig <= 'Z');
        if (prevLowerAlpha && currUpperAlpha) {
            return true;
        }
        const bool prevDigit = (prevOrig >= '0' && prevOrig <= '9');
        const bool currAlpha = (currOrig >= 'A' && currOrig <= 'Z') || (currOrig >= 'a' && currOrig <= 'z');
        if (prevDigit && currAlpha) {
            return true;
        }
    }
    return false;
}

bool isByteEndBoundaryAt(std::string_view lowerName, std::string_view origName, size_t byteEndPos) noexcept {
    if (byteEndPos >= lowerName.size()) {
        return true;
    }
    const unsigned char nextLower = static_cast<unsigned char>(lowerName[byteEndPos]);
    if (isSeparatorChar(nextLower) || isWordBoundaryAt(lowerName, origName, byteEndPos)) {
        return true;
    }
    if (byteEndPos > 0) {
        const unsigned char prevLower = static_cast<unsigned char>(lowerName[byteEndPos - 1]);
        const bool prevAlpha = (prevLower >= 'a' && prevLower <= 'z');
        // Digit immediately following a letter (e.g. "projectplan2")
        if (prevAlpha && nextLower >= '0' && nextLower <= '9') {
            return true;
        }
        // Season / episode tag immediately following a title (e.g. "LogS01E1", "DemoS01E2", "tutorial01e01")
        if (prevAlpha && (nextLower == 's' || nextLower == 'e') &&
            byteEndPos + 1 < lowerName.size() &&
            lowerName[byteEndPos + 1] >= '0' && lowerName[byteEndPos + 1] <= '9') {
            return true;
        }
    }
    return false;
}

uint16_t clampU16(size_t v) noexcept {
    constexpr size_t kMaxU16 = 65535;
    return static_cast<uint16_t>(v > kMaxU16 ? kMaxU16 : v);
}

bool isAllAsciiPrefix(std::string_view sv, size_t limit) noexcept {
    const size_t n = (std::min)(sv.size(), limit);
    for (size_t i = 0; i < n; ++i) {
        if (static_cast<unsigned char>(sv[i]) >= 0x80U) {
            return false;
        }
    }
    return true;
}

struct Utf16Mapper {
    std::vector<size_t> lowerCpToByteStart;
    std::vector<uint16_t> origCpToUtf16Offset;
    uint16_t origTotalUtf16 = 0;
    bool fastAscii = false;

    void init(std::string_view lowerName, std::string_view origName) {
        if (lowerName.size() == origName.size() &&
            isAllAsciiPrefix(lowerName, lowerName.size()) &&
            isAllAsciiPrefix(origName, origName.size())) {
            fastAscii = true;
            origTotalUtf16 = clampU16(origName.size());
            return;
        }

        fastAscii = false;
        lowerCpToByteStart.clear();
        size_t pos = 0;
        while (pos < lowerName.size()) {
            lowerCpToByteStart.push_back(pos);
            (void)nextUtf8Codepoint(lowerName, pos);
        }
        lowerCpToByteStart.push_back(lowerName.size());

        origCpToUtf16Offset.clear();
        size_t oPos = 0;
        size_t u16 = 0;
        while (oPos < origName.size()) {
            origCpToUtf16Offset.push_back(clampU16(u16));
            uint32_t cp = nextUtf8Codepoint(origName, oPos);
            u16 += (cp > 0xFFFFU) ? 2 : 1;
        }
        origTotalUtf16 = clampU16(u16);
        origCpToUtf16Offset.push_back(origTotalUtf16);
    }

    MatchSpan mapByteSpan(size_t byteStart, size_t byteEnd) const {
        if (byteEnd <= byteStart) {
            return MatchSpan{0, 0};
        }
        if (fastAscii) {
            uint16_t s = clampU16(byteStart);
            uint16_t e = clampU16(byteEnd);
            if (e > origTotalUtf16) {
                e = origTotalUtf16;
            }
            if (e <= s) {
                return MatchSpan{0, 0};
            }
            return MatchSpan{s, static_cast<uint16_t>(e - s)};
        }

        auto itStart = std::lower_bound(lowerCpToByteStart.begin(), lowerCpToByteStart.end(), byteStart);
        auto itEnd = std::lower_bound(lowerCpToByteStart.begin(), lowerCpToByteStart.end(), byteEnd);
        size_t cpStart = static_cast<size_t>(itStart - lowerCpToByteStart.begin());
        size_t cpEnd = static_cast<size_t>(itEnd - lowerCpToByteStart.begin());
        if (cpEnd == cpStart && byteEnd > byteStart && cpEnd + 1 < lowerCpToByteStart.size()) {
            ++cpEnd;
        }

        const size_t maxOrigCp = origCpToUtf16Offset.size() > 0 ? origCpToUtf16Offset.size() - 1 : 0;
        const size_t lowerTotalCp = lowerCpToByteStart.size() > 0 ? lowerCpToByteStart.size() - 1 : 0;

        size_t origStartCp = cpStart;
        size_t origEndCp = cpEnd;
        if (lowerTotalCp != maxOrigCp && lowerTotalCp > 0 && maxOrigCp > 0) {
            origStartCp = (cpStart * maxOrigCp) / lowerTotalCp;
            origEndCp = (cpEnd * maxOrigCp + lowerTotalCp - 1) / lowerTotalCp;
        }

        origStartCp = (std::min)(origStartCp, maxOrigCp);
        origEndCp = (std::min)(origEndCp, maxOrigCp);
        if (origEndCp <= origStartCp && origStartCp < maxOrigCp) {
            origEndCp = origStartCp + 1;
        }

        uint16_t u16Start = origCpToUtf16Offset[origStartCp];
        uint16_t u16End = origCpToUtf16Offset[origEndCp];
        if (u16End <= u16Start) {
            return MatchSpan{0, 0};
        }
        return MatchSpan{u16Start, static_cast<uint16_t>(u16End - u16Start)};
    }
};

bool matchSegmentAt(std::string_view text, size_t textStart, std::string_view seg, size_t& outEnd) {
    size_t ti = textStart;
    size_t pi = 0;
    while (pi < seg.size()) {
        if (ti >= text.size()) {
            return false;
        }
        if (seg[pi] == '?') {
            ++pi;
            (void)nextUtf8Codepoint(text, ti);
        } else {
            uint32_t cpP = nextUtf8Codepoint(seg, pi);
            uint32_t cpT = nextUtf8Codepoint(text, ti);
            if (cpP != cpT) {
                return false;
            }
        }
    }
    outEnd = ti;
    return true;
}

std::vector<MatchSpan> extractWildcardSpans(std::string_view lowerName,
                                            std::string_view origName,
                                            std::string_view pattern) {
    struct Seg {
        std::string_view text;
    };
    std::vector<Seg> segs;
    const bool startsWithStar = !pattern.empty() && pattern.front() == '*';
    const bool endsWithStar = !pattern.empty() && pattern.back() == '*';

    size_t i = 0;
    while (i < pattern.size()) {
        while (i < pattern.size() && pattern[i] == '*') {
            ++i;
        }
        if (i >= pattern.size()) {
            break;
        }
        size_t j = i;
        while (j < pattern.size() && pattern[j] != '*') {
            ++j;
        }
        segs.push_back(Seg{pattern.substr(i, j - i)});
        i = j;
    }

    if (segs.empty()) {
        return {};
    }

    std::vector<std::pair<size_t, size_t>> ranges(segs.size());
    const size_t stride = lowerName.size() + 1;
    std::vector<uint8_t> failed(segs.size() * stride, 0);

    auto searchSegments = [&](auto& self, size_t segIdx, size_t textPos) -> bool {
        if (segIdx == segs.size()) {
            return endsWithStar || textPos == lowerName.size();
        }
        if (failed[segIdx * stride + textPos] != 0) {
            return false;
        }
        const std::string_view seg = segs[segIdx].text;
        const bool mustStartHere = (segIdx == 0 && !startsWithStar);
        const bool isLastUnstarred = (segIdx + 1 == segs.size() && !endsWithStar);

        if (mustStartHere) {
            size_t endPos = 0;
            if (!matchSegmentAt(lowerName, textPos, seg, endPos)) {
                failed[segIdx * stride + textPos] = 1;
                return false;
            }
            ranges[segIdx] = {textPos, endPos};
            if (self(self, segIdx + 1, endPos)) {
                return true;
            }
            failed[segIdx * stride + textPos] = 1;
            return false;
        }

        bool hitAlreadyFailed = false;
        size_t pos = textPos;
        while (pos <= lowerName.size()) {
            if (failed[segIdx * stride + pos] != 0) {
                hitAlreadyFailed = true;
                break;
            }
            size_t endPos = 0;
            if (matchSegmentAt(lowerName, pos, seg, endPos)) {
                if (!isLastUnstarred || endPos == lowerName.size()) {
                    ranges[segIdx] = {pos, endPos};
                    if (self(self, segIdx + 1, endPos)) {
                        return true;
                    }
                }
            }
            if (pos >= lowerName.size()) {
                break;
            }
            (void)nextUtf8Codepoint(lowerName, pos);
        }
        size_t mark = textPos;
        while (mark < pos) {
            failed[segIdx * stride + mark] = 1;
            (void)nextUtf8Codepoint(lowerName, mark);
        }
        if (!hitAlreadyFailed && pos == lowerName.size()) {
            failed[segIdx * stride + pos] = 1;
        }
        return false;
    };

    if (!searchSegments(searchSegments, 0, 0)) {
        return {};
    }

    Utf16Mapper mapper;
    mapper.init(lowerName, origName);
    std::vector<MatchSpan> spans;
    spans.reserve(ranges.size());
    for (const auto& [bStart, bEnd] : ranges) {
        MatchSpan ms = mapper.mapByteSpan(bStart, bEnd);
        if (ms.len > 0) {
            spans.push_back(ms);
        }
    }
    coalesceSpans(spans);
    return spans;
}

void decodeLowerCodepointsInto(std::string_view lowerName,
                               std::string_view origName,
                               size_t maxCps,
                               std::vector<FuzzyCpInfo>& out) {
    out.clear();
    if (out.capacity() < (std::min)(lowerName.size(), maxCps)) {
        out.reserve((std::min)(lowerName.size(), maxCps));
    }
    size_t pos = 0;
    while (pos < lowerName.size() && out.size() < maxCps) {
        size_t start = pos;
        uint32_t cp = nextUtf8Codepoint(lowerName, pos);
        bool boundary = isWordBoundaryAt(lowerName, origName, start);
        bool endBoundary = isByteEndBoundaryAt(lowerName, origName, pos);
        out.push_back(FuzzyCpInfo{cp, start, pos, boundary, endBoundary});
    }
}

void decodeQueryCodepointsInto(std::string_view query,
                               size_t maxCps,
                               std::vector<uint32_t>& out) {
    out.clear();
    if (out.capacity() < (std::min)(query.size(), maxCps)) {
        out.reserve((std::min)(query.size(), maxCps));
    }
    size_t pos = 0;
    while (pos < query.size() && out.size() < maxCps) {
        out.push_back(nextUtf8Codepoint(query, pos));
    }
}

uint64_t asciiAlnumBit(unsigned char c) noexcept {
    if (c >= 'a' && c <= 'z') {
        return 1ULL << (c - 'a');
    }
    if (c >= '0' && c <= '9') {
        return 1ULL << (26 + (c - '0'));
    }
    return 0ULL;
}

uint64_t computeAsciiMask(std::string_view sv) noexcept {
    uint64_t mask = 0;
    for (unsigned char c : sv) {
        mask |= asciiAlnumBit(c);
    }
    return mask;
}

bool isCompoundSeparator(unsigned char c) noexcept {
    switch (c) {
        case ' ':
        case '_':
        case '-':
        case '.':
        case '\'':
            return true;
        default:
            return false;
    }
}

bool isCpSeparator(uint32_t cp) noexcept {
    return cp < 0x80U && isSeparatorChar(static_cast<unsigned char>(cp));
}

bool isEndBoundaryAt(const std::vector<FuzzyCpInfo>& cps, size_t endPos,
                     std::string_view lowerName, std::string_view origName) noexcept {
    if (endPos >= cps.size()) {
        return true;
    }
    if (endPos > 0 && cps[endPos - 1].endsAtBoundary) {
        return true;
    }
    return isByteEndBoundaryAt(lowerName, origName, cps[endPos].byteStart);
}

bool hasCompoundSeparator(std::string_view sv) noexcept {
    for (char c : sv) {
        if (isCompoundSeparator(static_cast<unsigned char>(c))) {
            return true;
        }
    }
    return false;
}

// Matches a compound query like "solaratlas" against "Solar Atlas (2024).mkv" or "Solar.Atlas.mp4"
// by skipping word separators (' ', '_', '-', '.', '\'') starting at a word boundary
// and ending on a word/season/number boundary so "solaratlas" never matches "solar_atlasian".
template <bool CollectSpans>
MatchResult trySeparatorAgnosticMatchImpl(std::string_view lowerName,
                                          std::string_view origName,
                                          std::string_view needle,
                                          size_t stemEnd,
                                          bool prefixOnly) {
    if (needle.size() < 3 || lowerName.size() <= needle.size() || hasCompoundSeparator(needle)) {
        return {};
    }
    if (prefixOnly && lowerName[0] != needle[0]) {
        return {};
    }

    int bestScore = 0;
    std::vector<std::pair<size_t, size_t>> bestChunks;
    std::vector<std::pair<size_t, size_t>> chunks;

    size_t startPos = prefixOnly ? 0 : lowerName.find(needle[0], 0);
    while (startPos != std::string_view::npos && startPos < lowerName.size()) {
        if (startPos == 0 ||
            (!isUtf8Cont(static_cast<unsigned char>(lowerName[startPos])) &&
             isWordBoundaryAt(lowerName, origName, startPos))) {
            size_t ti = startPos;
            size_t qi = 0;
            size_t sepGroups = 0;
            size_t maxChunkLen = 0;
            size_t singleCharChunks = 0;
            size_t currChunkLen = 0;
            size_t chunkStart = startPos;
            size_t chunkEnd = startPos;
            if constexpr (CollectSpans) {
                chunks.clear();
            }
            bool ok = true;

            while (qi < needle.size()) {
                if (ti >= lowerName.size()) {
                    ok = false;
                    break;
                }

                const unsigned char cq = static_cast<unsigned char>(needle[qi]);
                const unsigned char ct = static_cast<unsigned char>(lowerName[ti]);
                if (cq < 0x80U && ct < 0x80U) {
                    if (cq == ct) {
                        if (currChunkLen == 0) {
                            chunkStart = ti;
                        }
                        ++currChunkLen;
                        chunkEnd = ti + 1;
                        ++qi;
                        ++ti;
                        continue;
                    }
                    if (qi > 0 && isCompoundSeparator(ct)) {
                        if (currChunkLen > 0) {
                            if constexpr (CollectSpans) {
                                chunks.emplace_back(chunkStart, chunkEnd);
                            }
                            if (currChunkLen > maxChunkLen) {
                                maxChunkLen = currChunkLen;
                            }
                            if (currChunkLen == 1) {
                                ++singleCharChunks;
                            }
                            currChunkLen = 0;
                        }
                        ++sepGroups;
                        if (sepGroups > 3) {
                            ok = false;
                            break;
                        }
                        ++ti;
                        while (ti < lowerName.size() &&
                               static_cast<unsigned char>(lowerName[ti]) < 0x80U &&
                               isCompoundSeparator(static_cast<unsigned char>(lowerName[ti]))) {
                            ++ti;
                        }
                        continue;
                    }
                    ok = false;
                    break;
                }

                size_t nextQi = qi;
                size_t nextTi = ti;
                const uint32_t cpQ = nextUtf8Codepoint(needle, nextQi);
                const uint32_t cpT = nextUtf8Codepoint(lowerName, nextTi);

                if (cpQ == cpT) {
                    if (currChunkLen == 0) {
                        chunkStart = ti;
                    }
                    ++currChunkLen;
                    chunkEnd = nextTi;
                    qi = nextQi;
                    ti = nextTi;
                    continue;
                }

                // Skip one or more compound separators between matched chunks
                if (qi > 0 && cpT < 0x80U && isCompoundSeparator(static_cast<unsigned char>(cpT))) {
                    if (currChunkLen > 0) {
                        if constexpr (CollectSpans) {
                            chunks.emplace_back(chunkStart, chunkEnd);
                        }
                        if (currChunkLen > maxChunkLen) {
                            maxChunkLen = currChunkLen;
                        }
                        if (currChunkLen == 1) {
                            ++singleCharChunks;
                        }
                        currChunkLen = 0;
                    }
                    ++sepGroups;
                    if (sepGroups > 3) {
                        ok = false;
                        break;
                    }
                    ti = nextTi;
                    while (ti < lowerName.size() &&
                           static_cast<unsigned char>(lowerName[ti]) < 0x80U &&
                           isCompoundSeparator(static_cast<unsigned char>(lowerName[ti]))) {
                        ++ti;
                    }
                    continue;
                }

                ok = false;
                break;
            }

            if (ok && currChunkLen > 0) {
                if constexpr (CollectSpans) {
                    chunks.emplace_back(chunkStart, chunkEnd);
                }
                if (currChunkLen > maxChunkLen) {
                    maxChunkLen = currChunkLen;
                }
                if (currChunkLen == 1) {
                    ++singleCharChunks;
                }
            }

            if (ok && sepGroups >= 1 && maxChunkLen >= 2 && singleCharChunks <= 1 &&
                isByteEndBoundaryAt(lowerName, origName, ti)) {
                const size_t endPos = ti;
                const bool exactStem = (startPos == 0 && endPos == stemEnd);
                int score = 0;
                if (exactStem) {
                    score = 680;
                } else if (startPos == 0) {
                    const int lenDiff = static_cast<int>(
                        lowerName.size() > endPos ? (lowerName.size() - endPos) : 0);
                    score = 560 + (std::max)(0, 30 - lenDiff);
                } else {
                    const int posBonus = (std::max)(0, 20 - static_cast<int>(startPos));
                    score = 380 + posBonus;
                }
                if (score > bestScore) {
                    bestScore = score;
                    if constexpr (CollectSpans) {
                        bestChunks = chunks;
                    }
                }
            }
        }

        if (prefixOnly) {
            break;
        }
        startPos = lowerName.find(needle[0], startPos + 1);
    }

    if (bestScore <= 0) {
        return {};
    }

    if constexpr (!CollectSpans) {
        return MatchResult{true, bestScore, {}};
    } else {
        Utf16Mapper mapper;
        mapper.init(lowerName, origName);
        std::vector<MatchSpan> spans;
        spans.reserve(bestChunks.size());
        for (const auto& [bStart, bEnd] : bestChunks) {
            MatchSpan ms = mapper.mapByteSpan(bStart, bEnd);
            if (ms.len > 0) {
                spans.push_back(ms);
            }
        }
        coalesceSpans(spans);
        return MatchResult{true, bestScore, std::move(spans)};
    }
}

template <bool CollectSpans>
MatchResult tryFuzzySubsequenceImpl(const std::vector<FuzzyCpInfo>& nameCps,
                                    const std::vector<uint32_t>& qCps,
                                    std::string_view lowerName,
                                    std::string_view origName,
                                    FuzzyScratch& scratch) {
    const size_t n = nameCps.size();
    const size_t m = qCps.size();
    if (m == 0 || n == 0 || m > n) {
        return {};
    }

    // Fast subsequence pre-check requiring first match at a word boundary
    size_t qi = 0;
    for (size_t ni = 0; ni < n && qi < m; ++ni) {
        if (qi == 0 && ni > 0 && !nameCps[ni].isBoundary) {
            continue;
        }
        if (nameCps[ni].cp == qCps[qi]) {
            ++qi;
        }
    }
    if (qi < m) {
        return {};
    }

    // DP enforcing word-boundary starts and disciplined jumps:
    // consecutive chars, separator-only gaps, word-boundary landings, or small (<=2) in-word omissions.
    constexpr int kNegInf = -1000000;
    constexpr size_t kMaxBoundaryJumpGap = 16;
    scratch.prev.assign(n, kNegInf);
    scratch.curr.resize(n);
    scratch.parent.assign(m * n, -1);

    auto& prev = scratch.prev;
    auto& curr = scratch.curr;
    auto& parent = scratch.parent;

    for (size_t i = 0; i < n; ++i) {
        if (nameCps[i].cp == qCps[0] && (i == 0 || nameCps[i].isBoundary)) {
            int s = 60 + (i == 0 ? 30 : 18);
            s -= static_cast<int>((std::min<size_t>)(i, 18));
            prev[i] = s;
        }
    }

    for (size_t j = 1; j < m; ++j) {
        std::fill(curr.begin(), curr.end(), kNegInf);

        for (size_t i = j; i < n; ++i) {
            if (nameCps[i].cp != qCps[j]) {
                continue;
            }

            int bestHere = kNegInf;
            int16_t bestParent = -1;

            // 1. Consecutive match
            if (prev[i - 1] > kNegInf) {
                const int cand = prev[i - 1] + 24 + (nameCps[i].isBoundary ? 8 : 0);
                if (cand > bestHere) {
                    bestHere = cand;
                    bestParent = static_cast<int16_t>(i - 1);
                }
            }

            // 2. Separator-only jump (any number of consecutive separators between p and i)
            if (i >= 2 && isCpSeparator(nameCps[i - 1].cp)) {
                size_t p = i - 1;
                while (p > 0 && isCpSeparator(nameCps[p].cp)) {
                    --p;
                }
                if (p < i - 1 && !isCpSeparator(nameCps[p].cp) && prev[p] > kNegInf) {
                    const int gap = static_cast<int>(i - p - 1);
                    const int cand = prev[p] + 14 - gap * 2;
                    if (cand > bestHere) {
                        bestHere = cand;
                        bestParent = static_cast<int16_t>(p);
                    }
                }
            }

            // 3. Word-boundary landing (acronyms / word-prefix abbreviations like "seng" -> "search_engine")
            if (nameCps[i].isBoundary && i >= 2) {
                const size_t minP = (i > kMaxBoundaryJumpGap + 1) ? (i - kMaxBoundaryJumpGap - 1) : 0;
                for (size_t p = i - 1; p-- > minP;) {
                    if (prev[p] <= kNegInf) {
                        continue;
                    }
                    const int gap = static_cast<int>(i - p - 1);
                    const int cand = prev[p] + 14 - gap * 2;
                    if (cand > bestHere) {
                        bestHere = cand;
                        bestParent = static_cast<int16_t>(p);
                    }
                }
            }

            // 4. Small in-word omission (1-2 dropped chars, e.g. "docmnt" -> "document", "srch" -> "search")
            if (m >= 4 && !nameCps[i].isBoundary) {
                if (i >= 2 && prev[i - 2] > kNegInf) {
                    const int cand = prev[i - 2] - 10;
                    if (cand > bestHere) {
                        bestHere = cand;
                        bestParent = static_cast<int16_t>(i - 2);
                    }
                }
                if (i >= 3 && prev[i - 3] > kNegInf) {
                    const int cand = prev[i - 3] - 20;
                    if (cand > bestHere) {
                        bestHere = cand;
                        bestParent = static_cast<int16_t>(i - 3);
                    }
                }
            }

            if (bestParent >= 0) {
                curr[i] = bestHere;
                parent[j * n + i] = bestParent;
            }
        }
        prev.swap(curr);
    }

    int bestScore = kNegInf;
    int16_t endIdx = -1;
    for (size_t i = m - 1; i < n; ++i) {
        if (prev[i] > bestScore) {
            bestScore = prev[i];
            endIdx = static_cast<int16_t>(i);
        }
    }
    if (endIdx < 0 || bestScore < 45) {
        return {};
    }

    scratch.matchedIndices.resize(m);
    auto& matchedIndices = scratch.matchedIndices;
    int16_t curIdx = endIdx;
    for (size_t j = m; j-- > 0;) {
        if (curIdx < 0) {
            return {};
        }
        matchedIndices[j] = static_cast<size_t>(curIdx);
        if (j > 0) {
            curIdx = parent[j * n + static_cast<size_t>(curIdx)];
        }
    }

    // Quality gate: reject cross-word syllable stitching and scattered mid-word noise.
    size_t nonBoundaryJumps = 0;
    size_t nonBoundarySkipped = 0;
    size_t boundaryJumps = 0;
    size_t sepOnlyJumps = 0;
    size_t maxChunkLen = 1;
    size_t currChunkLen = 1;
    bool allBoundaryJumpsAreCodeId = true;

    for (size_t k = 1; k < m; ++k) {
        const size_t prevIdx = matchedIndices[k - 1];
        const size_t currIdx = matchedIndices[k];
        const size_t gap = currIdx - prevIdx - 1;
        if (gap == 0) {
            ++currChunkLen;
            if (currChunkLen > maxChunkLen) {
                maxChunkLen = currChunkLen;
            }
        } else {
            currChunkLen = 1;
            bool allSep = true;
            for (size_t s = prevIdx + 1; s < currIdx; ++s) {
                if (!isCpSeparator(nameCps[s].cp)) {
                    allSep = false;
                    break;
                }
            }
            if (allSep) {
                ++sepOnlyJumps;
            } else if (nameCps[currIdx].isBoundary) {
                ++boundaryJumps;
                const uint32_t prevChar = currIdx > 0 ? nameCps[currIdx - 1].cp : 0;
                const bool isCamel =
                    (lowerName.size() == origName.size() &&
                     nameCps[currIdx].byteStart < origName.size() &&
                     nameCps[currIdx].byteStart > 0 &&
                     origName[nameCps[currIdx].byteStart] >= 'A' &&
                     origName[nameCps[currIdx].byteStart] <= 'Z' &&
                     origName[nameCps[currIdx].byteStart - 1] >= 'a' &&
                     origName[nameCps[currIdx].byteStart - 1] <= 'z');
                if (prevChar != '_' && !isCamel) {
                    allBoundaryJumpsAreCodeId = false;
                }
            } else {
                ++nonBoundaryJumps;
                nonBoundarySkipped += gap;
            }
        }
    }

    const size_t firstMatched = matchedIndices.front();
    const size_t lastMatched = matchedIndices.back();
    const size_t totalSpan = lastMatched - firstMatched + 1;
    const bool endAligned = isEndBoundaryAt(nameCps, lastMatched + 1, lowerName, origName);

    // Case A: Separator-spelled match (e.g. "search" -> "s_e_a_r_c_h.txt")
    const bool isSepSpelled =
        (firstMatched == 0 && nonBoundaryJumps == 0 && boundaryJumps == 0 && sepOnlyJumps >= 1 &&
         endAligned);

    // Case B: Code identifier abbreviation (e.g. "seng" -> "search_engine.cpp" or "searchEngine")
    const bool isCodeAbbrev =
        (firstMatched == 0 && nonBoundaryJumps == 0 && boundaryJumps == 1 &&
         allBoundaryJumpsAreCodeId && maxChunkLen >= 3 && totalSpan <= m * 4 + 4);

    // Case C: Single-word minor missing-letter typo anchored at start & ending on word boundary
    // (e.g. "srch" -> "search.txt", "docmnt" -> "document.pdf", "solratls" -> "Solar Atlas (2024).mkv")
    const bool isCompactWordTypo =
        (firstMatched == 0 && m >= 4 && boundaryJumps == 0 && sepOnlyJumps <= 1 &&
         nonBoundaryJumps <= 2 && nonBoundarySkipped <= 2 && endAligned &&
         totalSpan <= m + sepOnlyJumps + 3);

    if (!isSepSpelled && !isCodeAbbrev && !isCompactWordTypo) {
        return {};
    }

    const int extraPenalty = static_cast<int>((std::min<size_t>)((n - m) / 2, 25));
    const int finalScore = std::clamp(bestScore - extraPenalty, 50, 180);

    if constexpr (!CollectSpans) {
        return MatchResult{true, finalScore, {}};
    } else {
        Utf16Mapper mapper;
        mapper.init(lowerName, origName);

        std::vector<MatchSpan> spans;
        spans.reserve(m);
        for (size_t idx : matchedIndices) {
            MatchSpan ms = mapper.mapByteSpan(nameCps[idx].byteStart, nameCps[idx].byteEnd);
            if (ms.len > 0) {
                spans.push_back(ms);
            }
        }
        coalesceSpans(spans);

        return MatchResult{true, finalScore, std::move(spans)};
    }
}

template <bool CollectSpans>
MatchResult tryTypoOrTranspositionImpl(const std::vector<FuzzyCpInfo>& nameCps,
                                       const std::vector<uint32_t>& qCps,
                                       std::string_view lowerName,
                                       std::string_view origName,
                                       bool allowTransposition) {
    const size_t n = nameCps.size();
    const size_t m = qCps.size();
    if (m < 4 || n == 0) {
        return {};
    }

    int bestScore = 0;
    size_t bestCpStart = 0;
    size_t bestCpEnd = 0;

    auto consider = [&](int score, size_t startCp, size_t endCp) {
        if (score > bestScore) {
            bestScore = score;
            bestCpStart = startCp;
            bestCpEnd = endCp;
        }
    };

    // 1. Adjacent transposition in window of length m (must start & end on word boundaries)
    if (allowTransposition && n >= m) {
        for (size_t pos = 0; pos <= n - m; ++pos) {
            if (pos > 0 && !nameCps[pos].isBoundary) {
                continue;
            }
            if (!isEndBoundaryAt(nameCps, pos + m, lowerName, origName)) {
                continue;
            }
            size_t diffCount = 0;
            size_t firstDiff = 0;
            size_t secondDiff = 0;
            for (size_t k = 0; k < m; ++k) {
                if (nameCps[pos + k].cp != qCps[k]) {
                    if (diffCount == 0) {
                        firstDiff = k;
                    } else if (diffCount == 1) {
                        secondDiff = k;
                    }
                    ++diffCount;
                    if (diffCount > 2) {
                        break;
                    }
                }
            }
            if (diffCount == 2 && secondDiff == firstDiff + 1 &&
                nameCps[pos + firstDiff].cp == qCps[secondDiff] &&
                nameCps[pos + secondDiff].cp == qCps[firstDiff]) {
                int s = (pos == 0) ? 110 : 95;
                consider(s, pos, pos + m);
            }
        }
    }

    // 2. Single-character substitution in window of length m (requires m >= 5, first char match, word-bounded)
    if (m >= 5 && n >= m) {
        for (size_t pos = 0; pos <= n - m; ++pos) {
            if (pos > 0 && !nameCps[pos].isBoundary) {
                continue;
            }
            if (!isEndBoundaryAt(nameCps, pos + m, lowerName, origName)) {
                continue;
            }
            if (nameCps[pos].cp != qCps[0]) {
                continue;
            }
            size_t diffCount = 0;
            for (size_t k = 0; k < m; ++k) {
                if (nameCps[pos + k].cp != qCps[k]) {
                    ++diffCount;
                    if (diffCount > 1) {
                        break;
                    }
                }
            }
            if (diffCount == 1) {
                int s = (pos == 0) ? 95 : 80;
                consider(s, pos, pos + m);
            }
        }
    }

    // 3. Single extra character in query (requires m >= 5, first char match, word-bounded)
    if (m >= 5 && n >= m - 1) {
        const size_t winLen = m - 1;
        for (size_t pos = 0; pos <= n - winLen; ++pos) {
            if (pos > 0 && !nameCps[pos].isBoundary) {
                continue;
            }
            if (!isEndBoundaryAt(nameCps, pos + winLen, lowerName, origName)) {
                continue;
            }
            if (nameCps[pos].cp != qCps[0]) {
                continue;
            }
            for (size_t skip = 1; skip < m; ++skip) {
                bool ok = true;
                size_t ni = 0;
                for (size_t qi = 0; qi < m; ++qi) {
                    if (qi == skip) {
                        continue;
                    }
                    if (nameCps[pos + ni].cp != qCps[qi]) {
                        ok = false;
                        break;
                    }
                    ++ni;
                }
                if (ok) {
                    int s = (pos == 0) ? 90 : 75;
                    consider(s, pos, pos + winLen);
                    break;
                }
            }
        }
    }

    if (bestScore <= 0) {
        return {};
    }

    if constexpr (!CollectSpans) {
        return MatchResult{true, std::clamp(bestScore, 50, 180), {}};
    } else {
        Utf16Mapper mapper;
        mapper.init(lowerName, origName);
        MatchSpan ms = mapper.mapByteSpan(nameCps[bestCpStart].byteStart,
                                          nameCps[bestCpEnd - 1].byteEnd);
        std::vector<MatchSpan> spans;
        if (ms.len > 0) {
            spans.push_back(ms);
        }
        return MatchResult{true, std::clamp(bestScore, 50, 180), std::move(spans)};
    }
}

}  // namespace

void coalesceSpans(std::vector<MatchSpan>& spans) {
    if (spans.empty()) {
        return;
    }
    spans.erase(std::remove_if(spans.begin(), spans.end(),
                               [](const MatchSpan& s) { return s.len == 0; }),
                spans.end());
    if (spans.empty()) {
        return;
    }
    std::sort(spans.begin(), spans.end(), [](const MatchSpan& a, const MatchSpan& b) {
        if (a.start != b.start) {
            return a.start < b.start;
        }
        return a.len < b.len;
    });
    std::vector<MatchSpan> merged;
    merged.reserve(spans.size());
    merged.push_back(spans[0]);
    for (size_t i = 1; i < spans.size(); ++i) {
        MatchSpan& back = merged.back();
        const uint32_t backEnd = static_cast<uint32_t>(back.start) + back.len;
        const uint32_t currEnd = static_cast<uint32_t>(spans[i].start) + spans[i].len;
        if (spans[i].start <= backEnd) {
            const uint32_t newEnd = (std::max)(backEnd, currEnd);
            back.len = static_cast<uint16_t>(newEnd - back.start);
        } else {
            merged.push_back(spans[i]);
        }
    }
    spans.swap(merged);
}

bool wildcardMatch(std::string_view text, std::string_view pattern) {
    size_t ti = 0;
    size_t pi = 0;
    size_t starPi = std::string_view::npos;
    size_t starTi = 0;

    while (ti < text.size()) {
        if (pi < pattern.size() && pattern[pi] == '*') {
            starPi = pi++;
            starTi = ti;
        } else if (pi < pattern.size() && pattern[pi] == '?') {
            ++pi;
            (void)nextUtf8Codepoint(text, ti);
        } else if (pi < pattern.size()) {
            size_t nextPi = pi;
            size_t nextTi = ti;
            uint32_t cpP = nextUtf8Codepoint(pattern, nextPi);
            uint32_t cpT = nextUtf8Codepoint(text, nextTi);
            if (cpP == cpT) {
                pi = nextPi;
                ti = nextTi;
            } else if (starPi != std::string_view::npos) {
                (void)nextUtf8Codepoint(text, starTi);
                ti = starTi;
                pi = starPi + 1;
            } else {
                return false;
            }
        } else if (starPi != std::string_view::npos) {
            (void)nextUtf8Codepoint(text, starTi);
            ti = starTi;
            pi = starPi + 1;
        } else {
            return false;
        }
    }

    while (pi < pattern.size() && pattern[pi] == '*') {
        ++pi;
    }
    return pi == pattern.size();
}

MatchResult matchName(std::string_view lowerName,
                      std::string_view origName,
                      const QueryTerm& term,
                      bool fuzzyEnabled) {
    if (term.lower.empty()) {
        return MatchResult{true, 0, {}};
    }
    if (lowerName.empty()) {
        return MatchResult{false, 0, {}};
    }

    if (term.hasWildcard) {
        if (!wildcardMatch(lowerName, term.lower)) {
            return MatchResult{false, 0, {}};
        }
        return MatchResult{true, 300, extractWildcardSpans(lowerName, origName, term.lower)};
    }

    const std::string_view needle = term.lower;

    // Tier 1a: Exact full name match
    if (lowerName == needle) {
        Utf16Mapper mapper;
        mapper.init(lowerName, origName);
        MatchSpan ms = mapper.mapByteSpan(0, lowerName.size());
        std::vector<MatchSpan> spans;
        if (ms.len > 0) {
            spans.push_back(ms);
        }
        return MatchResult{true, 1050, std::move(spans)};
    }

    // Tier 1b: Exact stem match (filename without final extension)
    const size_t lastSlash = lowerName.find_last_of("\\/");
    const size_t baseStart = (lastSlash == std::string_view::npos) ? 0 : (lastSlash + 1);
    const size_t lastDot = lowerName.rfind('.');
    const size_t stemEnd = (lastDot != std::string_view::npos && lastDot > baseStart)
                               ? lastDot
                               : lowerName.size();
    if (lastDot != std::string_view::npos && lastDot > baseStart) {
        std::string_view stem = lowerName.substr(baseStart, lastDot - baseStart);
        if (stem == needle) {
            Utf16Mapper mapper;
            mapper.init(lowerName, origName);
            MatchSpan ms = mapper.mapByteSpan(baseStart, lastDot);
            std::vector<MatchSpan> spans;
            if (ms.len > 0) {
                spans.push_back(ms);
            }
            return MatchResult{true, 1000, std::move(spans)};
        }
    }

    // Tier 2a: Prefix match (full leading word / season-tag boundary scores higher than partial word prefix)
    if (lowerName.starts_with(needle)) {
        const size_t endPos = needle.size();
        const bool validEnd = (endPos == lowerName.size()) ||
                              !isUtf8Cont(static_cast<unsigned char>(lowerName[endPos]));
        if (validEnd) {
            const int lenDiff = static_cast<int>(lowerName.size() - needle.size());
            const bool wholeTokenPrefix = isByteEndBoundaryAt(lowerName, origName, endPos);
            const int score = wholeTokenPrefix
                                  ? (630 + (std::max)(0, 30 - lenDiff))
                                  : (600 + (std::max)(0, 20 - lenDiff));
            Utf16Mapper mapper;
            mapper.init(lowerName, origName);
            MatchSpan ms = mapper.mapByteSpan(0, endPos);
            std::vector<MatchSpan> spans;
            if (ms.len > 0) {
                spans.push_back(ms);
            }
            return MatchResult{true, score, std::move(spans)};
        }
    }

    // Tier 2b: Separator-agnostic exact stem / prefix (e.g. "solaratlas" -> "Solar Atlas (2024).mkv")
    if (!term.isQuoted && !term.isPathQuery) {
        if (MatchResult sepPrefix =
                trySeparatorAgnosticMatchImpl<true>(lowerName, origName, needle, stemEnd, true);
            sepPrefix.matched) {
            return sepPrefix;
        }
    }

    // Tier 3a (Word-boundary substring) & Tier 4 (Plain substring)
    size_t firstSubPos = std::string_view::npos;
    size_t firstPartialBoundaryPos = std::string_view::npos;
    size_t searchFrom = 0;
    while (searchFrom <= lowerName.size()) {
        const size_t found = lowerName.find(needle, searchFrom);
        if (found == std::string_view::npos) {
            break;
        }
        const bool validStart = !isUtf8Cont(static_cast<unsigned char>(lowerName[found]));
        const size_t foundEnd = found + needle.size();
        const bool validEnd = (foundEnd == lowerName.size()) ||
                              !isUtf8Cont(static_cast<unsigned char>(lowerName[foundEnd]));
        if (validStart && validEnd) {
            if (firstSubPos == std::string_view::npos) {
                firstSubPos = found;
            }
            if (isWordBoundaryAt(lowerName, origName, found)) {
                if (isByteEndBoundaryAt(lowerName, origName, foundEnd)) {
                    const int posBonus = (std::max)(0, 25 - static_cast<int>(found));
                    Utf16Mapper mapper;
                    mapper.init(lowerName, origName);
                    MatchSpan ms = mapper.mapByteSpan(found, foundEnd);
                    std::vector<MatchSpan> spans;
                    if (ms.len > 0) {
                        spans.push_back(ms);
                    }
                    return MatchResult{true, 430 + posBonus, std::move(spans)};
                }
                if (firstPartialBoundaryPos == std::string_view::npos) {
                    firstPartialBoundaryPos = found;
                }
            }
        }
        searchFrom = found + 1;
    }

    if (firstPartialBoundaryPos != std::string_view::npos) {
        const int posBonus = (std::max)(0, 20 - static_cast<int>(firstPartialBoundaryPos));
        Utf16Mapper mapper;
        mapper.init(lowerName, origName);
        MatchSpan ms = mapper.mapByteSpan(firstPartialBoundaryPos, firstPartialBoundaryPos + needle.size());
        std::vector<MatchSpan> spans;
        if (ms.len > 0) {
            spans.push_back(ms);
        }
        return MatchResult{true, 400 + posBonus, std::move(spans)};
    }

    // Tier 3b: Separator-agnostic word-boundary match (e.g. "solaratlas" -> "Studio - Solar Atlas.mkv")
    if (!term.isQuoted && !term.isPathQuery) {
        if (MatchResult sepBoundary =
                trySeparatorAgnosticMatchImpl<true>(lowerName, origName, needle, stemEnd, false);
            sepBoundary.matched) {
            return sepBoundary;
        }
    }

    if (firstSubPos != std::string_view::npos) {
        const int posBonus = (std::max)(0, 20 - static_cast<int>(firstSubPos));
        Utf16Mapper mapper;
        mapper.init(lowerName, origName);
        MatchSpan ms = mapper.mapByteSpan(firstSubPos, firstSubPos + needle.size());
        std::vector<MatchSpan> spans;
        if (ms.len > 0) {
            spans.push_back(ms);
        }
        return MatchResult{true, 250 + posBonus, std::move(spans)};
    }

    // Tier 5: Disciplined fuzzy subsequence & word-bounded typo tolerance
    if (!fuzzyEnabled || term.isQuoted) {
        return MatchResult{false, 0, {}};
    }

    constexpr size_t kMaxNameCps = 256;
    constexpr size_t kMaxQueryCps = 64;
    FuzzyScratch scratch;
    std::vector<uint32_t> qCps;
    decodeQueryCodepointsInto(needle, kMaxQueryCps + 1, qCps);
    if (qCps.empty() || qCps.size() > kMaxQueryCps) {
        return MatchResult{false, 0, {}};
    }
    decodeLowerCodepointsInto(lowerName, origName, kMaxNameCps, scratch.nameCps);
    if (scratch.nameCps.empty()) {
        return MatchResult{false, 0, {}};
    }

    // Unless the query explicitly references '.' or a path, run fuzzy/typo matching
    // on the filename stem so stray letters from extensions (.json, .txt, .dll) cannot match.
    if (!term.isPathQuery && needle.find('.') == std::string_view::npos &&
        stemEnd < lowerName.size()) {
        while (!scratch.nameCps.empty() && scratch.nameCps.back().byteEnd > stemEnd) {
            scratch.nameCps.pop_back();
        }
        if (scratch.nameCps.empty()) {
            return MatchResult{false, 0, {}};
        }
    }

    if (MatchResult fuzzyRes =
            tryFuzzySubsequenceImpl<true>(scratch.nameCps, qCps, lowerName, origName, scratch);
        fuzzyRes.matched) {
        return fuzzyRes;
    }

    if (qCps.size() >= 4) {
        if (MatchResult typoRes =
                tryTypoOrTranspositionImpl<true>(scratch.nameCps, qCps, lowerName, origName, true);
            typoRes.matched) {
            return typoRes;
        }
        // Also allow typo/transposition across compound separators (e.g. "sloaratlas" -> "Solar.Atlas.1.2024.mp4")
        if (!term.isPathQuery && !hasCompoundSeparator(needle)) {
            scratch.strippedCps.clear();
            for (const auto& info : scratch.nameCps) {
                if (info.cp < 0x80U && isCompoundSeparator(static_cast<unsigned char>(info.cp))) {
                    continue;
                }
                scratch.strippedCps.push_back(info);
            }
            if (scratch.strippedCps.size() < scratch.nameCps.size() &&
                scratch.strippedCps.size() >= qCps.size() - 1) {
                if (MatchResult sepTypoRes = tryTypoOrTranspositionImpl<true>(
                        scratch.strippedCps, qCps, lowerName, origName, true);
                    sepTypoRes.matched) {
                    return sepTypoRes;
                }
            }
        }
    }

    return MatchResult{false, 0, {}};
}

PreparedTerm prepareTerm(const QueryTerm& term) {
    PreparedTerm pt;
    pt.term = &term;
    pt.asciiMask = computeAsciiMask(term.lower);
    pt.isAsciiOnly = isAllAsciiPrefix(term.lower, term.lower.size());
    pt.hasCompoundSep = hasCompoundSeparator(term.lower);
    if (!term.hasWildcard && !term.isQuoted && !term.lower.empty()) {
        decodeQueryCodepointsInto(term.lower, 65, pt.queryCps);
    }
    return pt;
}

int matchNameDirectScore(std::string_view lowerName,
                         std::string_view origName,
                         const PreparedTerm& pt) noexcept {
    if (!pt.term || pt.term->lower.empty() || lowerName.empty()) {
        return 0;
    }
    const QueryTerm& term = *pt.term;
    const std::string_view needle = term.lower;

    if (term.hasWildcard) {
        return wildcardMatch(lowerName, needle) ? 300 : 0;
    }

    if (lowerName.size() < needle.size()) {
        return 0;
    }

    if (lowerName == needle) {
        return 1050;
    }

    const size_t lastSlash = lowerName.find_last_of("\\/");
    const size_t baseStart = (lastSlash == std::string_view::npos) ? 0 : (lastSlash + 1);
    const size_t lastDot = lowerName.rfind('.');
    const size_t stemEnd = (lastDot != std::string_view::npos && lastDot > baseStart)
                               ? lastDot
                               : lowerName.size();
    if (lastDot != std::string_view::npos && lastDot > baseStart) {
        if (lowerName.substr(baseStart, lastDot - baseStart) == needle) {
            return 1000;
        }
    }

    if (lowerName.starts_with(needle)) {
        const size_t endPos = needle.size();
        const bool validEnd = (endPos == lowerName.size()) ||
                              !isUtf8Cont(static_cast<unsigned char>(lowerName[endPos]));
        if (validEnd) {
            const int lenDiff = static_cast<int>(lowerName.size() - needle.size());
            const bool wholeTokenPrefix = isByteEndBoundaryAt(lowerName, origName, endPos);
            return wholeTokenPrefix
                       ? (630 + (std::max)(0, 30 - lenDiff))
                       : (600 + (std::max)(0, 20 - lenDiff));
        }
    }

    if (!term.isQuoted && !term.isPathQuery && !pt.hasCompoundSep &&
        needle.size() >= 3 && lowerName.size() > needle.size()) {
        const MatchResult sepPrefix =
            trySeparatorAgnosticMatchImpl<false>(lowerName, origName, needle, stemEnd, true);
        if (sepPrefix.matched) {
            return sepPrefix.score;
        }
    }

    size_t firstSubPos = std::string_view::npos;
    size_t firstPartialBoundaryPos = std::string_view::npos;
    size_t searchFrom = 0;
    while (searchFrom <= lowerName.size()) {
        const size_t found = lowerName.find(needle, searchFrom);
        if (found == std::string_view::npos) {
            break;
        }
        const bool validStart = !isUtf8Cont(static_cast<unsigned char>(lowerName[found]));
        const size_t foundEnd = found + needle.size();
        const bool validEnd = (foundEnd == lowerName.size()) ||
                              !isUtf8Cont(static_cast<unsigned char>(lowerName[foundEnd]));
        if (validStart && validEnd) {
            if (firstSubPos == std::string_view::npos) {
                firstSubPos = found;
            }
            if (isWordBoundaryAt(lowerName, origName, found)) {
                if (isByteEndBoundaryAt(lowerName, origName, foundEnd)) {
                    const int posBonus = (std::max)(0, 25 - static_cast<int>(found));
                    return 430 + posBonus;
                }
                if (firstPartialBoundaryPos == std::string_view::npos) {
                    firstPartialBoundaryPos = found;
                }
            }
        }
        searchFrom = found + 1;
    }

    if (firstPartialBoundaryPos != std::string_view::npos) {
        const int posBonus = (std::max)(0, 20 - static_cast<int>(firstPartialBoundaryPos));
        return 400 + posBonus;
    }

    if (!term.isQuoted && !term.isPathQuery && !pt.hasCompoundSep &&
        needle.size() >= 3 && lowerName.size() > needle.size()) {
        const MatchResult sepBoundary =
            trySeparatorAgnosticMatchImpl<false>(lowerName, origName, needle, stemEnd, false);
        if (sepBoundary.matched) {
            return sepBoundary.score;
        }
    }

    if (firstSubPos != std::string_view::npos) {
        const int posBonus = (std::max)(0, 20 - static_cast<int>(firstSubPos));
        return 250 + posBonus;
    }

    return 0;
}

int matchNameFuzzyScore(std::string_view lowerName,
                        std::string_view origName,
                        const PreparedTerm& pt,
                        FuzzyScratch& scratch) {
    if (!pt.term || pt.term->lower.empty() || lowerName.empty() ||
        pt.term->isQuoted || pt.term->hasWildcard) {
        return 0;
    }
    const QueryTerm& term = *pt.term;
    const std::string_view needle = term.lower;
    const size_t qCount = pt.queryCps.size();
    constexpr size_t kMaxNameCps = 256;
    constexpr size_t kMaxQueryCps = 64;
    if (qCount == 0 || qCount > kMaxQueryCps) {
        return 0;
    }

    const size_t minNeededBytes = (qCount >= 4) ? (qCount - 1) : qCount;
    if (lowerName.size() < minNeededBytes) {
        return 0;
    }

    const size_t lastSlash = lowerName.find_last_of("\\/");
    const size_t baseStart = (lastSlash == std::string_view::npos) ? 0 : (lastSlash + 1);
    const size_t lastDot = lowerName.rfind('.');
    const size_t stemEnd = (lastDot != std::string_view::npos && lastDot > baseStart)
                               ? lastDot
                               : lowerName.size();
    const bool clipToStem = (!term.isPathQuery && needle.find('.') == std::string_view::npos &&
                             stemEnd < lowerName.size());
    const size_t checkByteEnd = clipToStem ? stemEnd : lowerName.size();
    if (checkByteEnd < minNeededBytes) {
        return 0;
    }

    int missingMaskCount = 0;
    if (pt.asciiMask != 0) {
        const uint64_t nameMask = computeAsciiMask(lowerName.substr(0, checkByteEnd));
        const uint64_t missing = pt.asciiMask & ~nameMask;
        missingMaskCount = static_cast<int>(std::popcount(missing));
        const int maxAllowedMissing = (qCount >= 4) ? 1 : 0;
        if (missingMaskCount > maxAllowedMissing) {
            return 0;
        }
    }

    decodeLowerCodepointsInto(lowerName, origName, kMaxNameCps, scratch.nameCps);
    if (scratch.nameCps.empty()) {
        return 0;
    }

    if (clipToStem) {
        while (!scratch.nameCps.empty() && scratch.nameCps.back().byteEnd > stemEnd) {
            scratch.nameCps.pop_back();
        }
        if (scratch.nameCps.empty()) {
            return 0;
        }
    }

    if (missingMaskCount == 0) {
        const MatchResult fuzzyRes =
            tryFuzzySubsequenceImpl<false>(scratch.nameCps, pt.queryCps, lowerName, origName, scratch);
        if (fuzzyRes.matched) {
            return fuzzyRes.score;
        }
    }

    if (qCount >= 4) {
        const bool allowTransp = (missingMaskCount == 0);
        const MatchResult typoRes =
            tryTypoOrTranspositionImpl<false>(scratch.nameCps, pt.queryCps, lowerName, origName, allowTransp);
        if (typoRes.matched) {
            return typoRes.score;
        }
        if (!term.isPathQuery && !pt.hasCompoundSep) {
            scratch.strippedCps.clear();
            for (const auto& info : scratch.nameCps) {
                if (info.cp < 0x80U && isCompoundSeparator(static_cast<unsigned char>(info.cp))) {
                    continue;
                }
                scratch.strippedCps.push_back(info);
            }
            if (scratch.strippedCps.size() < scratch.nameCps.size() &&
                scratch.strippedCps.size() >= qCount - 1) {
                const MatchResult sepTypoRes = tryTypoOrTranspositionImpl<false>(
                    scratch.strippedCps, pt.queryCps, lowerName, origName, allowTransp);
                if (sepTypoRes.matched) {
                    return sepTypoRes.score;
                }
            }
        }
    }

    return 0;
}

}  // namespace searcher
