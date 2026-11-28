#include "search/query_parser.hpp"
#include "util/utf8.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace searcher {

namespace {

constexpr uint64_t kTicksPerSecond = 10000000ULL;
constexpr uint64_t kTicksPerHour = 3600ULL * kTicksPerSecond;
constexpr uint64_t kTicksPerDay = 86400ULL * kTicksPerSecond;

std::string asciiLower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string_view trimAscii(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string normalizeBackslashes(std::string_view sv) {
    std::string out(sv);
    std::replace(out.begin(), out.end(), '/', '\\');
    return out;
}

struct Token {
    std::string text;
    bool isQuoted = false;
    bool isNegatedQuoted = false;
};

std::vector<Token> tokenize(std::string_view input) {
    std::vector<Token> tokens;
    size_t i = 0;
    const size_t n = input.size();

    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(input[i]))) {
            ++i;
        }
        if (i >= n) {
            break;
        }

        if (input[i] == '"') {
            ++i;
            std::string val;
            while (i < n && input[i] != '"') {
                val.push_back(input[i]);
                ++i;
            }
            if (i < n && input[i] == '"') {
                ++i;
            }
            if (!val.empty()) {
                tokens.push_back(Token{std::move(val), true, false});
            }
            continue;
        }

        if ((input[i] == '!' || input[i] == '-') && i + 1 < n && input[i + 1] == '"') {
            i += 2;
            std::string val;
            while (i < n && input[i] != '"') {
                val.push_back(input[i]);
                ++i;
            }
            if (i < n && input[i] == '"') {
                ++i;
            }
            if (!val.empty()) {
                tokens.push_back(Token{std::move(val), true, true});
            }
            continue;
        }

        std::string val;
        while (i < n && !std::isspace(static_cast<unsigned char>(input[i]))) {
            if (input[i] == '"') {
                ++i;
                while (i < n && input[i] != '"') {
                    val.push_back(input[i]);
                    ++i;
                }
                if (i < n && input[i] == '"') {
                    ++i;
                }
            } else {
                val.push_back(input[i]);
                ++i;
            }
        }
        if (!val.empty()) {
            tokens.push_back(Token{std::move(val), false, false});
        }
    }

    return tokens;
}

template <typename T>
void tightenMin(std::optional<T>& target, T val) {
    if (!target.has_value() || val > *target) {
        target = val;
    }
}

template <typename T>
void tightenMax(std::optional<T>& target, T val) {
    if (!target.has_value() || val < *target) {
        target = val;
    }
}

std::optional<int64_t> parseSizeValue(std::string_view sv) {
    sv = trimAscii(sv);
    if (sv.empty()) {
        return std::nullopt;
    }

    size_t numEnd = 0;
    bool seenDigit = false;
    bool seenDot = false;
    while (numEnd < sv.size()) {
        unsigned char ch = static_cast<unsigned char>(sv[numEnd]);
        if (ch >= '0' && ch <= '9') {
            seenDigit = true;
            ++numEnd;
        } else if (ch == '.' && !seenDot) {
            seenDot = true;
            ++numEnd;
        } else {
            break;
        }
    }
    if (!seenDigit) {
        return std::nullopt;
    }

    std::string numStr(sv.substr(0, numEnd));
    char* endPtr = nullptr;
    double number = std::strtod(numStr.c_str(), &endPtr);
    if (endPtr == numStr.c_str() || !std::isfinite(number) || number < 0.0) {
        return std::nullopt;
    }

    std::string unit = asciiLower(trimAscii(sv.substr(numEnd)));
    double mult = 1.0;
    if (unit.empty() || unit == "b" || unit == "bytes") {
        mult = 1.0;
    } else if (unit == "k" || unit == "kb" || unit == "kib") {
        mult = 1024.0;
    } else if (unit == "m" || unit == "mb" || unit == "mib") {
        mult = 1024.0 * 1024.0;
    } else if (unit == "g" || unit == "gb" || unit == "gib") {
        mult = 1024.0 * 1024.0 * 1024.0;
    } else if (unit == "t" || unit == "tb" || unit == "tib") {
        mult = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    } else {
        return std::nullopt;
    }

    double total = number * mult;
    if (total > static_cast<double>((std::numeric_limits<int64_t>::max)())) {
        return (std::numeric_limits<int64_t>::max)();
    }
    return static_cast<int64_t>(total);
}

void applySizeDirective(std::string_view expr, ParsedQuery& q) {
    expr = trimAscii(expr);
    if (expr.empty()) {
        return;
    }

    std::string lowerExpr = asciiLower(expr);
    if (lowerExpr == "empty") {
        tightenMin(q.minSize, int64_t{0});
        tightenMax(q.maxSize, int64_t{0});
        return;
    }

    size_t dots = expr.find("..");
    if (dots != std::string_view::npos) {
        auto left = trimAscii(expr.substr(0, dots));
        auto right = trimAscii(expr.substr(dots + 2));
        if (!left.empty()) {
            if (auto v = parseSizeValue(left)) {
                tightenMin(q.minSize, *v);
            }
        }
        if (!right.empty()) {
            if (auto v = parseSizeValue(right)) {
                tightenMax(q.maxSize, *v);
            }
        }
        return;
    }

    if (expr.starts_with(">=")) {
        if (auto v = parseSizeValue(expr.substr(2))) {
            tightenMin(q.minSize, *v);
        }
    } else if (expr.starts_with("<=")) {
        if (auto v = parseSizeValue(expr.substr(2))) {
            tightenMax(q.maxSize, *v);
        }
    } else if (expr.starts_with('>')) {
        if (auto v = parseSizeValue(expr.substr(1))) {
            int64_t bound = (*v < (std::numeric_limits<int64_t>::max)()) ? (*v + 1) : *v;
            tightenMin(q.minSize, bound);
        }
    } else if (expr.starts_with('<')) {
        if (auto v = parseSizeValue(expr.substr(1))) {
            int64_t bound = (*v > 0) ? (*v - 1) : int64_t{-1};
            tightenMax(q.maxSize, bound);
        }
    } else if (expr.starts_with('=')) {
        if (auto v = parseSizeValue(expr.substr(1))) {
            tightenMin(q.minSize, *v);
            tightenMax(q.maxSize, *v);
        }
    } else {
        if (auto v = parseSizeValue(expr)) {
            tightenMin(q.minSize, *v);
            tightenMax(q.maxSize, *v);
        }
    }
}

uint64_t fileTimeToUint64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) |
           static_cast<uint64_t>(ft.dwLowDateTime);
}

FILETIME uint64ToFileTime(uint64_t v) {
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(v & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>((v >> 32) & 0xFFFFFFFFULL);
    return ft;
}

bool localSystemTimeToUtcTicks(const SYSTEMTIME& localSt, uint64_t& outUtcTicks) {
    SYSTEMTIME utcSt{};
    FILETIME ft{};
    if (TzSpecificLocalTimeToSystemTime(nullptr, &localSt, &utcSt)) {
        if (SystemTimeToFileTime(&utcSt, &ft)) {
            outUtcTicks = fileTimeToUint64(ft);
            return true;
        }
    }
    FILETIME localFt{};
    if (!SystemTimeToFileTime(&localSt, &localFt)) {
        return false;
    }
    if (!LocalFileTimeToFileTime(&localFt, &ft)) {
        return false;
    }
    outUtcTicks = fileTimeToUint64(ft);
    return true;
}

bool isLeapYear(uint16_t y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

uint16_t daysInMonth(uint16_t y, uint16_t m) {
    static constexpr uint16_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) {
        return 0;
    }
    if (m == 2 && isLeapYear(y)) {
        return 29;
    }
    return kDays[m - 1];
}

bool parseDateDigits(std::string_view s, uint16_t& out) {
    if (s.empty()) {
        return false;
    }
    uint32_t acc = 0;
    for (char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
        acc = acc * 10U + static_cast<uint32_t>(c - '0');
    }
    if (acc > static_cast<uint32_t>((std::numeric_limits<uint16_t>::max)())) {
        return false;
    }
    out = static_cast<uint16_t>(acc);
    return true;
}

bool parseYyyyMmDd(std::string_view sv, uint16_t& year, uint16_t& month, uint16_t& day) {
    sv = trimAscii(sv);
    if (sv.size() != 10 || sv[4] != '-' || sv[7] != '-') {
        return false;
    }
    if (!parseDateDigits(sv.substr(0, 4), year) ||
        !parseDateDigits(sv.substr(5, 2), month) ||
        !parseDateDigits(sv.substr(8, 2), day)) {
        return false;
    }
    if (year < 1601 || month < 1 || month > 12) {
        return false;
    }
    const uint16_t maxDay = daysInMonth(year, month);
    if (day < 1 || day > maxDay) {
        return false;
    }
    return true;
}

bool dateStartUtcTicks(uint16_t year, uint16_t month, uint16_t day, uint64_t& outTicks) {
    SYSTEMTIME st{};
    st.wYear = year;
    st.wMonth = month;
    st.wDay = day;
    st.wHour = 0;
    st.wMinute = 0;
    st.wSecond = 0;
    st.wMilliseconds = 0;
    return localSystemTimeToUtcTicks(st, outTicks);
}

bool dateEndUtcTicks(uint16_t year, uint16_t month, uint16_t day, uint64_t& outTicks) {
    SYSTEMTIME st{};
    st.wYear = year;
    st.wMonth = month;
    st.wDay = day;
    st.wHour = 23;
    st.wMinute = 59;
    st.wSecond = 59;
    st.wMilliseconds = 999;
    uint64_t base = 0;
    if (!localSystemTimeToUtcTicks(st, base)) {
        return false;
    }
    // Fill the final millisecond (1 ms = 10,000 ticks of 100 ns)
    outTicks = base + 9999ULL;
    return true;
}

bool parseDateRangeUtcTicks(std::string_view sv, uint64_t& outStart, uint64_t& outEnd) {
    sv = trimAscii(sv);
    if (sv.size() == 4) {
        uint16_t year = 0;
        if (!parseDateDigits(sv, year) || year < 1601) {
            return false;
        }
        return dateStartUtcTicks(year, 1, 1, outStart) &&
               dateEndUtcTicks(year, 12, 31, outEnd);
    }
    if (sv.size() == 7 && sv[4] == '-') {
        uint16_t year = 0;
        uint16_t month = 0;
        if (!parseDateDigits(sv.substr(0, 4), year) ||
            !parseDateDigits(sv.substr(5, 2), month) ||
            year < 1601 || month < 1 || month > 12) {
            return false;
        }
        const uint16_t lastDay = daysInMonth(year, month);
        return dateStartUtcTicks(year, month, 1, outStart) &&
               dateEndUtcTicks(year, month, lastDay, outEnd);
    }
    uint16_t y = 0, m = 0, d = 0;
    if (!parseYyyyMmDd(sv, y, m, d)) {
        return false;
    }
    return dateStartUtcTicks(y, m, d, outStart) && dateEndUtcTicks(y, m, d, outEnd);
}

uint64_t shiftLocalDaysStartUtc(const SYSTEMTIME& localDayStart, uint64_t daysBack, uint64_t fallbackUtc) {
    if (daysBack == 0) {
        uint64_t utc = 0;
        return localSystemTimeToUtcTicks(localDayStart, utc) ? utc : fallbackUtc;
    }
    FILETIME localFt{};
    const uint64_t delta = daysBack * kTicksPerDay;
    if (SystemTimeToFileTime(&localDayStart, &localFt)) {
        const uint64_t localTicks = fileTimeToUint64(localFt);
        const uint64_t targetLocalTicks = (localTicks >= delta) ? (localTicks - delta) : 0ULL;
        FILETIME targetLocalFt = uint64ToFileTime(targetLocalTicks);
        SYSTEMTIME targetSt{};
        uint64_t targetUtc = 0;
        if (FileTimeToSystemTime(&targetLocalFt, &targetSt) &&
            localSystemTimeToUtcTicks(targetSt, targetUtc)) {
            return targetUtc;
        }
    }
    return fallbackUtc >= delta ? (fallbackUtc - delta) : 0ULL;
}

bool parseRelativeDurationMinUtc(std::string_view lowerExpr, uint64_t& outMinUtc) {
    if (lowerExpr.size() < 2) {
        return false;
    }
    uint64_t unitTicks = 0;
    switch (lowerExpr.back()) {
        case 'h': unitTicks = kTicksPerHour; break;
        case 'd': unitTicks = kTicksPerDay; break;
        case 'w': unitTicks = 7ULL * kTicksPerDay; break;
        case 'm': unitTicks = 30ULL * kTicksPerDay; break;
        default: return false;
    }
    const std::string_view digits = lowerExpr.substr(0, lowerExpr.size() - 1);
    for (char c : digits) {
        if (c < '0' || c > '9') {
            return false;
        }
    }

    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    const uint64_t nowUtc = fileTimeToUint64(nowFt);
    const uint64_t maxCount = nowUtc / unitTicks;

    uint64_t count = 0;
    bool overflowed = false;
    for (char c : digits) {
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (d > maxCount || count > (maxCount - d) / 10ULL) {
            overflowed = true;
            break;
        }
        count = count * 10ULL + d;
    }
    const uint64_t offset = overflowed ? nowUtc : (count * unitTicks);
    outMinUtc = nowUtc - offset;
    return true;
}

void applyDateModifiedDirective(std::string_view expr, ParsedQuery& q) {
    expr = trimAscii(expr);
    if (expr.empty()) {
        return;
    }

    std::string lowerExpr = asciiLower(expr);

    SYSTEMTIME localNow{};
    GetLocalTime(&localNow);

    SYSTEMTIME localTodayStart{};
    localTodayStart.wYear = localNow.wYear;
    localTodayStart.wMonth = localNow.wMonth;
    localTodayStart.wDay = localNow.wDay;

    uint64_t todayStartUtc = 0;
    if (!localSystemTimeToUtcTicks(localTodayStart, todayStartUtc)) {
        return;
    }

    if (lowerExpr == "today") {
        tightenMin(q.minModified, todayStartUtc);
        return;
    }

    if (lowerExpr == "yesterday") {
        const uint64_t yestStartUtc = shiftLocalDaysStartUtc(localTodayStart, 1ULL, todayStartUtc);
        tightenMin(q.minModified, yestStartUtc);
        if (todayStartUtc > 0) {
            tightenMax(q.maxModified, todayStartUtc - 1ULL);
        }
        return;
    }

    if (lowerExpr == "week") {
        const uint64_t weekTicks = 7ULL * kTicksPerDay;
        tightenMin(q.minModified, todayStartUtc >= weekTicks ? todayStartUtc - weekTicks : 0ULL);
        return;
    }

    if (lowerExpr == "month") {
        const uint64_t monthTicks = 30ULL * kTicksPerDay;
        tightenMin(q.minModified, todayStartUtc >= monthTicks ? todayStartUtc - monthTicks : 0ULL);
        return;
    }

    if (lowerExpr == "year") {
        const uint64_t yearTicks = 365ULL * kTicksPerDay;
        tightenMin(q.minModified, todayStartUtc >= yearTicks ? todayStartUtc - yearTicks : 0ULL);
        return;
    }

    if (lowerExpr == "thisweek") {
        const uint64_t daysSinceStart = static_cast<uint64_t>(localNow.wDayOfWeek);
        const uint64_t weekStartUtc =
            shiftLocalDaysStartUtc(localTodayStart, daysSinceStart, todayStartUtc);
        tightenMin(q.minModified, weekStartUtc);
        return;
    }

    if (lowerExpr == "lastweek") {
        const uint64_t daysSinceStart = static_cast<uint64_t>(localNow.wDayOfWeek);
        const uint64_t thisWeekStartUtc =
            shiftLocalDaysStartUtc(localTodayStart, daysSinceStart, todayStartUtc);
        const uint64_t lastWeekStartUtc =
            shiftLocalDaysStartUtc(localTodayStart, daysSinceStart + 7ULL, todayStartUtc);
        tightenMin(q.minModified, lastWeekStartUtc);
        if (thisWeekStartUtc > 0) {
            tightenMax(q.maxModified, thisWeekStartUtc - 1ULL);
        }
        return;
    }

    if (lowerExpr == "thismonth") {
        uint64_t monthStartUtc = 0;
        if (dateStartUtcTicks(localNow.wYear, localNow.wMonth, 1, monthStartUtc)) {
            tightenMin(q.minModified, monthStartUtc);
        }
        return;
    }

    if (lowerExpr == "lastmonth") {
        uint16_t prevYear = localNow.wYear;
        uint16_t prevMonth = localNow.wMonth;
        if (prevMonth == 1) {
            if (prevYear <= 1601) {
                return;
            }
            prevMonth = 12;
            --prevYear;
        } else {
            --prevMonth;
        }
        uint64_t prevMonthStartUtc = 0;
        uint64_t thisMonthStartUtc = 0;
        if (dateStartUtcTicks(prevYear, prevMonth, 1, prevMonthStartUtc) &&
            dateStartUtcTicks(localNow.wYear, localNow.wMonth, 1, thisMonthStartUtc)) {
            tightenMin(q.minModified, prevMonthStartUtc);
            if (thisMonthStartUtc > 0) {
                tightenMax(q.maxModified, thisMonthStartUtc - 1ULL);
            }
        }
        return;
    }

    if (lowerExpr == "thisyear") {
        uint64_t yearStartUtc = 0;
        if (dateStartUtcTicks(localNow.wYear, 1, 1, yearStartUtc)) {
            tightenMin(q.minModified, yearStartUtc);
        }
        return;
    }

    uint64_t relMinUtc = 0;
    if (parseRelativeDurationMinUtc(lowerExpr, relMinUtc)) {
        tightenMin(q.minModified, relMinUtc);
        return;
    }

    size_t dots = expr.find("..");
    if (dots != std::string_view::npos) {
        auto left = trimAscii(expr.substr(0, dots));
        auto right = trimAscii(expr.substr(dots + 2));
        if (!left.empty()) {
            uint64_t s = 0, e = 0;
            if (parseDateRangeUtcTicks(left, s, e)) {
                tightenMin(q.minModified, s);
            }
        }
        if (!right.empty()) {
            uint64_t s = 0, e = 0;
            if (parseDateRangeUtcTicks(right, s, e)) {
                tightenMax(q.maxModified, e);
            }
        }
        return;
    }

    uint64_t s = 0, e = 0;
    if (expr.starts_with(">=")) {
        if (parseDateRangeUtcTicks(expr.substr(2), s, e)) {
            tightenMin(q.minModified, s);
        }
    } else if (expr.starts_with("<=")) {
        if (parseDateRangeUtcTicks(expr.substr(2), s, e)) {
            tightenMax(q.maxModified, e);
        }
    } else if (expr.starts_with('>')) {
        if (parseDateRangeUtcTicks(expr.substr(1), s, e)) {
            const uint64_t bound = (e < (std::numeric_limits<uint64_t>::max)()) ? (e + 1ULL) : e;
            tightenMin(q.minModified, bound);
        }
    } else if (expr.starts_with('<')) {
        if (parseDateRangeUtcTicks(expr.substr(1), s, e)) {
            tightenMax(q.maxModified, s > 0 ? s - 1ULL : 0ULL);
        }
    } else if (expr.starts_with('=')) {
        if (parseDateRangeUtcTicks(expr.substr(1), s, e)) {
            tightenMin(q.minModified, s);
            tightenMax(q.maxModified, e);
        }
    } else {
        if (parseDateRangeUtcTicks(expr, s, e)) {
            tightenMin(q.minModified, s);
            tightenMax(q.maxModified, e);
        }
    }
}

void addExtensionList(std::string_view list,
                      std::vector<std::string>& outExts,
                      std::vector<uint16_t>& outHashes) {
    size_t start = 0;
    while (start <= list.size()) {
        size_t sep = list.find_first_of(";,", start);
        std::string_view item =
            (sep == std::string_view::npos) ? list.substr(start) : list.substr(start, sep - start);
        item = trimAscii(item);
        while (!item.empty() && item.front() == '.') {
            item.remove_prefix(1);
        }
        if (!item.empty()) {
            std::string lowerExt = toLowerUtf8(item);
            if (!lowerExt.empty()) {
                if (std::find(outExts.begin(), outExts.end(), lowerExt) == outExts.end()) {
                    outExts.push_back(lowerExt);
                    outHashes.push_back(hashExtLower(lowerExt));
                }
            }
        }
        if (sep == std::string_view::npos) {
            break;
        }
        start = sep + 1;
    }
}

std::optional<std::string> parseDriveLetter(std::string_view sv) {
    sv = trimAscii(sv);
    if ((sv.size() == 1 || (sv.size() == 2 && sv[1] == ':')) &&
        std::isalpha(static_cast<unsigned char>(sv[0]))) {
        return std::string(1, static_cast<char>(std::tolower(static_cast<unsigned char>(sv[0]))));
    }
    return std::nullopt;
}

void addPathFilter(std::vector<std::string>& out, std::string_view rest) {
    std::string p = normalizeBackslashes(toLowerUtf8(rest));
    if (!p.empty()) {
        out.push_back(std::move(p));
    }
}

void addTerm(std::string raw, bool isQuoted, ParsedQuery& q) {
    if (raw.empty()) {
        return;
    }
    QueryTerm term;
    term.raw = std::move(raw);
    term.isQuoted = isQuoted;
    term.hasWildcard = !isQuoted && (term.raw.find('*') != std::string::npos ||
                                     term.raw.find('?') != std::string::npos);
    term.isPathQuery =
        (term.raw.find('\\') != std::string::npos || term.raw.find('/') != std::string::npos);
    term.lower = toLowerUtf8(term.raw);
    if (term.isPathQuery) {
        std::replace(term.lower.begin(), term.lower.end(), '/', '\\');
    }
    q.terms.push_back(std::move(term));
}

bool tryApplyNegatedDirective(std::string_view body, ParsedQuery& q) {
    const size_t colonPos = body.find(':');
    if (colonPos == std::string_view::npos) {
        return false;
    }

    const std::string lowerPrefix = asciiLower(body.substr(0, colonPos));
    const std::string_view rest = body.substr(colonPos + 1);

    if (lowerPrefix == "ext") {
        addExtensionList(rest, q.excludedExtensions, q.excludedExtHashes);
        return true;
    }
    if (lowerPrefix == "folder" || lowerPrefix == "dir") {
        if (rest.empty()) {
            q.excludeFolders = true;
        } else {
            std::string neg = toLowerUtf8(rest);
            if (!neg.empty()) {
                q.negatedTerms.push_back(std::move(neg));
            }
        }
        return true;
    }
    if (lowerPrefix == "file") {
        if (rest.empty()) {
            q.excludeFiles = true;
        } else {
            std::string neg = toLowerUtf8(rest);
            if (!neg.empty()) {
                q.negatedTerms.push_back(std::move(neg));
            }
        }
        return true;
    }
    if (lowerPrefix == "is") {
        const std::string lowerRest = asciiLower(rest);
        if (lowerRest == "folder" || lowerRest == "dir") {
            q.excludeFolders = true;
            return true;
        }
        if (lowerRest == "file") {
            q.excludeFiles = true;
            return true;
        }
        return false;
    }
    if (lowerPrefix == "path") {
        addPathFilter(q.excludedPathFilters, rest);
        return true;
    }
    if (lowerPrefix == "drive") {
        if (auto dl = parseDriveLetter(rest)) {
            if (std::find(q.excludedDrives.begin(), q.excludedDrives.end(), *dl) ==
                q.excludedDrives.end()) {
                q.excludedDrives.push_back(std::move(*dl));
            }
        }
        return true;
    }
    if (body.size() == 2 && std::isalpha(static_cast<unsigned char>(body[0])) && body[1] == ':') {
        std::string dl(1, static_cast<char>(std::tolower(static_cast<unsigned char>(body[0]))));
        if (std::find(q.excludedDrives.begin(), q.excludedDrives.end(), dl) ==
            q.excludedDrives.end()) {
            q.excludedDrives.push_back(std::move(dl));
        }
        return true;
    }
    return false;
}

}  // namespace

bool ParsedQuery::isEmpty() const {
    return terms.empty() && negatedTerms.empty() && typeFilter == TypeFilter::All &&
           !excludeFolders && !excludeFiles && extensions.empty() &&
           excludedExtensions.empty() && pathFilters.empty() && excludedPathFilters.empty() &&
           driveFilter.empty() && excludedDrives.empty() && !minSize.has_value() &&
           !maxSize.has_value() && !minModified.has_value() && !maxModified.has_value();
}

ParsedQuery parseQuery(std::string_view input) {
    ParsedQuery q;
    auto tokens = tokenize(input);

    for (auto& tok : tokens) {
        if (tok.isNegatedQuoted) {
            std::string neg = toLowerUtf8(tok.text);
            if (!neg.empty()) {
                q.negatedTerms.push_back(std::move(neg));
            }
            continue;
        }

        if (tok.isQuoted) {
            addTerm(std::move(tok.text), true, q);
            continue;
        }

        const std::string& raw = tok.text;

        if ((raw[0] == '!' || raw[0] == '-') && raw.size() > 1) {
            const std::string_view body = std::string_view(raw).substr(1);
            if (!tryApplyNegatedDirective(body, q)) {
                std::string neg = toLowerUtf8(body);
                if (!neg.empty()) {
                    q.negatedTerms.push_back(std::move(neg));
                }
            }
            continue;
        }
        if (raw == "!" || raw == "-") {
            continue;
        }

        std::string lowerPrefix;
        const size_t colonPos = raw.find(':');
        if (colonPos != std::string::npos) {
            lowerPrefix = asciiLower(std::string_view(raw).substr(0, colonPos));
            std::string_view rest = std::string_view(raw).substr(colonPos + 1);

            if (lowerPrefix == "ext") {
                addExtensionList(rest, q.extensions, q.extHashes);
                continue;
            }
            if (lowerPrefix == "folder" || lowerPrefix == "dir") {
                q.typeFilter = TypeFilter::Folders;
                if (!rest.empty()) {
                    addTerm(std::string(rest), false, q);
                }
                continue;
            }
            if (lowerPrefix == "file") {
                q.typeFilter = TypeFilter::Files;
                if (!rest.empty()) {
                    addTerm(std::string(rest), false, q);
                }
                continue;
            }
            if (lowerPrefix == "is") {
                std::string lowerRest = asciiLower(rest);
                if (lowerRest == "folder" || lowerRest == "dir") {
                    q.typeFilter = TypeFilter::Folders;
                    continue;
                }
                if (lowerRest == "file") {
                    q.typeFilter = TypeFilter::Files;
                    continue;
                }
            }
            if (lowerPrefix == "path") {
                addPathFilter(q.pathFilters, rest);
                continue;
            }
            if (lowerPrefix == "drive") {
                if (auto dl = parseDriveLetter(rest)) {
                    q.driveFilter = std::move(*dl);
                }
                continue;
            }
            if (lowerPrefix == "size") {
                applySizeDirective(rest, q);
                continue;
            }
            if (lowerPrefix == "dm" || lowerPrefix == "datemodified") {
                applyDateModifiedDirective(rest, q);
                continue;
            }

            // Standalone drive specifier like "C:" or "D:" (without trailing path)
            if (raw.size() == 2 && std::isalpha(static_cast<unsigned char>(raw[0])) &&
                raw[1] == ':') {
                q.driveFilter = std::string(
                    1, static_cast<char>(std::tolower(static_cast<unsigned char>(raw[0]))));
                continue;
            }
        }

        addTerm(raw, false, q);
    }

    return q;
}

}  // namespace searcher
