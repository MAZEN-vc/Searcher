#pragma once

#include "app/updater.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/file_index.hpp"
#include "index/index_manager.hpp"
#include "search/search_engine.hpp"
#include "util/json.hpp"
#include "util/paths.hpp"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace searcher {

class IWindowHost {
public:
    virtual ~IWindowHost() = default;

    virtual HWND hwnd() const = 0;
    virtual void postToUiThread(std::function<void()> fn) = 0;
    virtual void sendToWeb(std::string_view jsonMessage) = 0;
    virtual void sendToWebWide(const std::wstring& jsonWide) = 0;

    virtual std::string systemTheme() const = 0;
    virtual std::string windowMode() const = 0;
    virtual std::string hotkeyFallbackNotice() const = 0;
    virtual WindowBounds currentExpandedBounds() const = 0;

    virtual bool isWidgetHost() const { return false; }
    virtual WidgetBounds currentWidgetBounds() const { return {}; }
    virtual void handleWidgetControl(const std::string& op, const Json& payload) {
        (void)op;
        (void)payload;
    }
    virtual void onSettingsOrStateMutated(bool frecencyChanged = false) {
        (void)frecencyChanged;
    }

    virtual bool applySettings(const AppSettings& settings, std::string* hotkeyWarningOut) = 0;
    virtual void setWindowMode(const std::string& mode) = 0;
    virtual void resizeCompact(int heightDip) = 0;
    virtual void handleWindowControl(const std::string& op) = 0;
    virtual void beginModal() = 0;
    virtual void endModal() = 0;
    virtual void requestQuit() = 0;
    virtual void persistSettingsAsync() {}
};

class IpcBridge {
public:
    IpcBridge(
        IWindowHost& host,
        FileIndex& index,
        FrecencyStore& frecency,
        IndexManager& indexManager,
        SearchEngine& searchEngine,
        AppSettings& settings);
    ~IpcBridge();

    IpcBridge(const IpcBridge&) = delete;
    IpcBridge& operator=(const IpcBridge&) = delete;

    void stop();

    void triggerIndexRebuildAsync();
    void persistSettingsAsync();

    // Must be called on the UI thread.
    void handleWebMessage(std::string_view rawJson);

    // Thread-safe push event emitters (marshal to UI thread automatically).
    void emitIndexStatus(const IndexStatus& status);
    void emitWindowShown();
    void emitWindowModeChanged(const std::string& mode);
    void emitSystemThemeChanged(const std::string& theme);
    void emitOpenSettings(const std::string& tab = "general", bool hideOnClose = false);
    void emitSettingsChanged(const AppSettings& settings);
    void emitFrecencyChanged();
    void emitSetSearchQuery(const std::string& query);
    void emitDrivesChanged(const std::vector<DriveInfo>& drives);
    void emitUpdateAvailable(const UpdateInfo& info);
    void emitUpdateProgress(const std::string& stage, int percent, const std::string& message);

    static Json indexStatusToJson(const IndexStatus& status);

private:
    void sendResponse(int64_t reqId, bool ok, Json data, const std::string& error = {});
    void sendEvent(const std::string& eventName, Json data);
    void enqueueBgTask(std::function<void()> task);
    void bgWorkerLoop();

    void handleInit(int64_t reqId);
    void handleSearch(const Json& payload);
    void handleRequestMetadata(int64_t reqId, const Json& payload);
    void handleAction(int64_t reqId, const Json& payload);
    void handlePreview(int64_t reqId, const Json& payload);
    void handleSaveSettings(int64_t reqId, const Json& payload);
    void handleResetSettings(int64_t reqId);
    void handleExportSettings(int64_t reqId);
    void handleImportSettings(int64_t reqId, const Json& payload);
    void handlePickFolder(int64_t reqId, const Json& payload);
    void handleRebuildIndex(int64_t reqId);
    void handleClearFrecency(int64_t reqId);
    void handleAddRecentSearch(const Json& payload);
    void handleTogglePin(int64_t reqId, const Json& payload);
    void handleSetWindowMode(int64_t reqId, const Json& payload);
    void handleResizeCompact(const Json& payload);
    void handleWindowControl(const Json& payload);
    void handleSetupElevatedTask(int64_t reqId);
    void handleRemoveElevatedTask(int64_t reqId);
    void handleRelaunchElevated(int64_t reqId);
    void handleGetFrecent(int64_t reqId, const Json& payload);
    void handleGetDrives(int64_t reqId);
    void handleWidgetControl(int64_t reqId, const Json& payload);
    void handleCopyText(int64_t reqId, const Json& payload);
    void handleStatPath(int64_t reqId, const Json& payload);
    void handleCheckForUpdates(int64_t reqId);
    void handleInstallUpdate(int64_t reqId, const Json& payload);
    void handleOpenExternalUrl(int64_t reqId, const Json& payload);
    void scheduleStartupUpdateCheck();

    void applyAndPersistSettings(
        AppSettings next,
        bool* hotkeyOkOut = nullptr,
        std::string* hotkeyWarnOut = nullptr,
        bool preserveLiveBounds = true,
        bool forceSyncStartup = false);
    bool flushSettingsToDisk(const AppSettings& snapshot, uint64_t gen);

    IWindowHost& host_;
    FileIndex& index_;
    FrecencyStore& frecency_;
    IndexManager& indexManager_;
    SearchEngine& searchEngine_;
    AppSettings& settings_;

    std::atomic<bool> stopping_{false};
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::atomic<bool> updateInstalling_{false};
    bool startupUpdateScheduled_ = false;
    std::atomic<uint64_t> latestSearchReqId_{0};
    std::mutex bgMutex_;
    std::condition_variable bgCv_;
    std::deque<std::function<void()>> bgQueue_;
    std::thread bgThread_;

    std::mutex settingsSaveMutex_;
    uint64_t settingsSaveGen_ = 0;
    uint64_t settingsSavedGen_ = 0;
    AppSettings latestSettingsToSave_;
};

}  // namespace searcher
