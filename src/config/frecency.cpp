#include "config/frecency.hpp"
#include "util/json.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace searcher {

namespace {
constexpr size_t kMaxFrecencyEntries = 5000;
constexpr double kHalfLifeDays = 10.0;
constexpr double kLn2 = 0.6931471805599453;

std::string normalizeFrecencyKey(std::string_view pathUtf8) {
    if (pathUtf8.empty()) {
        return {};
    }
    std::string norm(pathUtf8);
    for (char& ch : norm) {
        if (ch == '/') {
            ch = '\\';
        }
    }
    while (norm.size() > 3 && norm.back() == '\\') {
        norm.pop_back();
    }
    return toLowerUtf8(norm);
}
} // namespace

std::wstring FrecencyStore::defaultFilePath() {
    return getDataDir() + L"\\frecency.json";
}

uint64_t FrecencyStore::nowUnixSeconds() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now).count());
}

double FrecencyStore::decayedScore(const FrecencyEntry& entry, uint64_t nowSec) {
    if (entry.score <= 0.0) {
        return 0.0;
    }
    if (nowSec <= entry.lastAccess) {
        return entry.score;
    }
    const double ageDays = static_cast<double>(nowSec - entry.lastAccess) / 86400.0;
    const double decay = std::exp(-kLn2 * (ageDays / kHalfLifeDays));
    return entry.score * decay;
}

bool FrecencyStore::load(const std::wstring& path) {
    const std::wstring target = path.empty() ? defaultFilePath() : path;
    auto text = readFileText(target);
    if (!text.has_value()) {
        return false;
    }
    auto parsed = Json::parse(*text);
    if (!parsed.has_value() || !parsed->isObject()) {
        return false;
    }

    std::unordered_map<std::string, FrecencyEntry> loaded;
    for (const auto& [key, val] : parsed->asObject()) {
        if (!val.isObject()) continue;
        FrecencyEntry e;
        e.score = val.at("score").asDouble(0.0);
        e.lastAccess = static_cast<uint64_t>(std::max<int64_t>(0, val.at("lastAccess").asInt(0)));
        e.count = static_cast<uint32_t>(std::max<int64_t>(0, val.at("count").asInt(0)));
        if (e.score > 0.0) {
            std::string normKey = normalizeFrecencyKey(key);
            if (!normKey.empty()) {
                auto [it, inserted] = loaded.emplace(std::move(normKey), e);
                if (!inserted) {
                    it->second.score = std::max(it->second.score, e.score);
                    it->second.lastAccess = std::max(it->second.lastAccess, e.lastAccess);
                    it->second.count = std::max(it->second.count, e.count);
                }
            }
        }
    }

    std::unique_lock lock(mutex_);
    entries_ = std::move(loaded);
    version_.fetch_add(1, std::memory_order_release);
    return true;
}

bool FrecencyStore::save(const std::wstring& path) const {
    const std::wstring target = path.empty() ? defaultFilePath() : path;
    Json root = Json::object();

    {
        std::shared_lock lock(mutex_);
        for (const auto& [key, entry] : entries_) {
            Json obj = Json::object();
            obj["score"] = Json(entry.score);
            obj["lastAccess"] = Json(entry.lastAccess);
            obj["count"] = Json(entry.count);
            root[key] = std::move(obj);
        }
    }

    return writeFileAtomic(target, root.dump(2));
}

void FrecencyStore::recordAccess(std::string_view pathUtf8) {
    const std::string lower = normalizeFrecencyKey(pathUtf8);
    if (lower.empty()) {
        return;
    }
    const uint64_t nowSec = nowUnixSeconds();

    std::unique_lock lock(mutex_);
    auto& entry = entries_[lower];
    const double current = decayedScore(entry, nowSec);
    entry.score = std::min(1000.0, current + 120.0);
    entry.lastAccess = nowSec;
    entry.count += 1;

    if (entries_.size() > kMaxFrecencyEntries) {
        std::vector<std::pair<std::string, double>> ranked;
        ranked.reserve(entries_.size());
        for (const auto& [k, e] : entries_) {
            ranked.emplace_back(k, decayedScore(e, nowSec));
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });
        const size_t keepCount = kMaxFrecencyEntries - (kMaxFrecencyEntries / 10);
        for (size_t i = keepCount; i < ranked.size(); ++i) {
            entries_.erase(ranked[i].first);
        }
    }
    version_.fetch_add(1, std::memory_order_release);
}

int FrecencyStore::getBoost(std::string_view pathUtf8) const {
    const std::string lower = normalizeFrecencyKey(pathUtf8);
    if (lower.empty()) {
        return 0;
    }

    const uint64_t nowSec = nowUnixSeconds();
    std::shared_lock lock(mutex_);
    const auto it = entries_.find(lower);
    if (it == entries_.end()) {
        return 0;
    }
    const double score = decayedScore(it->second, nowSec);
    return std::clamp(static_cast<int>(std::lround(score)), 0, 350);
}

std::vector<std::pair<std::string, int>> FrecencyStore::snapshotBoosts() const {
    const uint64_t nowSec = nowUnixSeconds();
    std::vector<std::pair<std::string, int>> out;
    std::shared_lock lock(mutex_);
    out.reserve(entries_.size());
    for (const auto& [key, entry] : entries_) {
        const int boost = std::clamp(static_cast<int>(std::lround(decayedScore(entry, nowSec))), 0, 350);
        if (boost > 0) {
            out.emplace_back(key, boost);
        }
    }
    return out;
}

void FrecencyStore::clear() {
    std::unique_lock lock(mutex_);
    entries_.clear();
    version_.fetch_add(1, std::memory_order_release);
}

size_t FrecencyStore::size() const {
    std::shared_lock lock(mutex_);
    return entries_.size();
}

uint64_t FrecencyStore::version() const noexcept {
    return version_.load(std::memory_order_acquire);
}

} // namespace searcher
