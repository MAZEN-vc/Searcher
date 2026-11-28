#pragma once

#include "config/settings.hpp"
#include "index/exclusion_filter.hpp"
#include "index/file_index.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace searcher {

enum class IndexState {
    Idle,
    LoadingCache,
    Indexing,
    Ready,
    Error
};

struct IndexStatus {
    IndexState state = IndexState::Idle;
    std::string stateText = "idle";
    size_t totalItems = 0;
    size_t hydratedItems = 0;
    size_t totalFileItems = 0;
    bool metadataHydrating = false;
    std::string activeVolume;
    bool usedNtfs = false;
    bool needsElevationForNtfs = false;
    std::string message;
    double elapsedMs = 0.0;
};

struct MetadataItem {
    uint32_t id = 0;
    int64_t size = -1;
    uint64_t modified = 0;
};

class IndexManager {
public:
    IndexManager(FileIndex& index, const AppSettings& settings, std::wstring cachePath = L"");
    ~IndexManager();

    IndexManager(const IndexManager&) = delete;
    IndexManager& operator=(const IndexManager&) = delete;

    void setStatusCallback(std::function<void(const IndexStatus&)> cb);

    void start();
    void stop();
    void rebuild();
    void updateSettings(const AppSettings& settings);
    bool flushCacheNow();

    IndexStatus status() const;

    std::vector<MetadataItem> resolveMetadataBatch(const std::vector<uint32_t>& ids);

private:
    void stopLocked();
    bool buildFreshIndex(
        FileIndex& buildTarget,
        const AppSettings& localSettings,
        const ExclusionFilter& filter,
        bool publishProgress,
        bool& usedNtfs,
        bool& needsElevation
    );
    void workerMain(bool forceFreshBuild);
    void publishStatus(const IndexStatus& st);

    FileIndex& index_;
    std::wstring cachePath_;

    mutable std::mutex settingsMutex_;
    AppSettings settings_;

    mutable std::mutex statusMutex_;
    IndexStatus status_;
    std::function<void(const IndexStatus&)> statusCb_;

    std::mutex lifecycleMutex_;
    std::atomic<bool> stopFlag_{false};
    std::atomic<bool> rebuildRequested_{false};
    HANDLE stopEvent_ = nullptr;
    HANDLE wakeEvent_ = nullptr;
    std::thread workerThread_;
};

} // namespace searcher
