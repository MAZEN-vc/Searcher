#pragma once

#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/file_index.hpp"
#include "search/fuzzy_matcher.hpp"
#include "search/query_parser.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace searcher {

enum class SortField {
    Relevance,
    Name,
    Path,
    Size,
    Modified,
    Type
};

struct SearchRequest {
    uint64_t requestId = 0;
    std::string query;
    std::string chipQuery;
    SortField sortBy = SortField::Relevance;
    bool sortAsc = false;
    int limit = 0;
};

struct SearchHit {
    uint32_t id = 0;
    std::string name;
    std::string parentPath;
    std::string fullPath;
    std::string ext;
    bool isDir = false;
    bool isHidden = false;
    bool hasMeta = false;
    int64_t size = -1;
    uint64_t modified = 0;
    int score = 0;
    std::vector<MatchSpan> spans;
};

struct SearchResponse {
    uint64_t requestId = 0;
    std::vector<SearchHit> hits;
    size_t totalMatches = 0;
    double elapsedMs = 0.0;
};

class SearchEngine {
public:
    SearchEngine(FileIndex& index, FrecencyStore& frecency);
    ~SearchEngine();

    SearchEngine(const SearchEngine&) = delete;
    SearchEngine& operator=(const SearchEngine&) = delete;

    void updateSettings(const AppSettings& settings);

    SearchResponse searchSync(const SearchRequest& req,
                              const std::atomic<uint64_t>* cancelGen = nullptr,
                              uint64_t myGen = 0);

    void searchAsync(const SearchRequest& req,
                     std::function<void(SearchResponse)> onComplete);

    void stop();

private:
    void workerLoop();
    void poolLoop(size_t workerIdx);

    template <typename Fn>
    void runParallel(Fn&& fn);

    FileIndex& index_;
    FrecencyStore& frecency_;

    std::mutex settingsMutex_;
    AppSettings settings_;

    struct FrecencySnapshot {
        uint64_t indexEpoch = 0;
        uint64_t frecencyVersion = 0;
        uint64_t timeBucket = 0;
        std::unordered_map<uint32_t, int> map;
        std::vector<std::pair<uint32_t, int>> sorted;
    };

    std::mutex frecencyCacheMutex_;
    std::shared_ptr<const FrecencySnapshot> frecencyCache_;

    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> stopping_{false};

    std::mutex queueMutex_;
    std::condition_variable cv_;
    bool hasPending_ = false;
    SearchRequest pendingReq_;
    std::function<void(SearchResponse)> pendingCallback_;
    uint64_t pendingGen_ = 0;
    std::thread worker_;

    std::mutex poolDispatchMutex_;
    std::mutex poolMutex_;
    std::condition_variable poolStartCv_;
    std::condition_variable poolDoneCv_;
    bool poolStop_ = false;
    uint64_t poolTaskEpoch_ = 0;
    size_t poolActiveCount_ = 0;
    std::function<void(size_t, size_t)> poolTask_;
    std::vector<std::thread> poolThreads_;
};

}  // namespace searcher
