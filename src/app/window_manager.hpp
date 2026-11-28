#pragma once

#include "app/ipc_bridge.hpp"
#include "app/tray_icon.hpp"
#include "app/widget_window.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/file_index.hpp"
#include "index/index_manager.hpp"
#include "search/search_engine.hpp"
#include "shell/icon_cache.hpp"
#include "util/paths.hpp"

#include <windows.h>
#include <objbase.h>
#include <wrl/client.h>
#include <WebView2.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

struct IWICImagingFactory;

namespace searcher {

struct LaunchOptions {
    bool minimized = false;
    std::wstring devUiDir;
};

class WindowManager : public IWindowHost {
public:
    WindowManager(
        HINSTANCE hInstance,
        FileIndex& index,
        FrecencyStore& frecency,
        IndexManager& indexManager,
        SearchEngine& searchEngine,
        AppSettings& settings,
        LaunchOptions options);
    ~WindowManager() override;

    WindowManager(const WindowManager&) = delete;
    WindowManager& operator=(const WindowManager&) = delete;

    bool initialize();
    void shutdown();

    static UINT quitWindowMessage();
    static UINT activateWindowMessage();

    // IWindowHost
    HWND hwnd() const override { return hwnd_; }
    void postToUiThread(std::function<void()> fn) override;
    void sendToWeb(std::string_view jsonMessage) override;
    void sendToWebWide(const std::wstring& jsonWide) override;

    std::string systemTheme() const override { return currentSystemTheme_; }
    std::string windowMode() const override { return windowMode_; }
    std::string hotkeyFallbackNotice() const override { return hotkeyFallbackNotice_; }
    WindowBounds currentExpandedBounds() const override;

    WidgetBounds currentWidgetBounds() const override;
    void handleWidgetControl(const std::string& op, const Json& payload) override;
    void onSettingsOrStateMutated(bool frecencyChanged = false) override;

    bool applySettings(const AppSettings& settings, std::string* hotkeyWarningOut) override;
    void setWindowMode(const std::string& mode) override;
    void resizeCompact(int heightDip) override;
    void handleWindowControl(const std::string& op) override;
    void beginModal() override;
    void endModal() override;
    void requestQuit() override;
    void persistSettingsAsync() override;

    void showWindow();
    void hideWindow();
    void toggleWindow();

    void openSearchInMainWindow(const std::string& query);
    void openSettingsTab(const std::string& tab);
    void broadcastStateChange(bool frecencyChanged);
    void requestSharedWebViewEnvironment(std::function<void(ICoreWebView2Environment*)> cb);
    HRESULT serveWebResource(
        ICoreWebView2Environment* env,
        ICoreWebView2WebResourceRequestedEventArgs* args,
        IWindowHost& targetHost,
        std::unordered_map<uint64_t, PendingWebResource>& pendingResources,
        uint64_t& nextToken,
        const std::atomic<bool>& targetShuttingDown);

private:
    static LRESULT CALLBACK wndProcSetup(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK wndProcThunk(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void initWebView2();
    void ensureWebViewEnvironment();
    void setMemoryUsageTarget(bool low);
    void flushPendingSyncOnShow();
    void onWebViewCreated(ICoreWebView2Controller* controller);
    HRESULT handleWebResourceRequested(ICoreWebView2* sender, ICoreWebView2WebResourceRequestedEventArgs* args);
    void layoutWebView();
    void drainUiTasks();

    void applyDwmAttributes(bool draggingOrResizing = false);
    std::string detectSystemTheme() const;
    bool registerConfiguredHotkey(
        uint32_t mods,
        uint32_t vk,
        const std::string& displayLabel,
        bool allowFallback,
        std::string* noticeOut);

    int dipToPx(int dip) const;
    int pxToDip(int px) const;
    HMONITOR monitorUnderCursor() const;
    void positionCompactWindow(bool centerOnCursorMonitor);
    void positionExpandedWindow();
    void captureExpandedBounds();

    void scheduleSuspendIfHidden();
    void cancelSuspendTimer();
    void toggleDesktopWidget();

    void startResourceWorker();
    void stopResourceWorker();
    void resourceLoop();
    void enqueueResourceTask(std::function<void(IWICImagingFactory*)> fn);
    static void completeDeferredWebResourceFor(
        ICoreWebView2Environment* env,
        const std::atomic<bool>& shuttingDown,
        std::unordered_map<uint64_t, PendingWebResource>& pendingResources,
        uint64_t token,
        int status,
        const wchar_t* reason,
        const void* data,
        size_t size,
        std::string mime,
        std::string cacheControl,
        std::string extraHeaders = {});

    HINSTANCE hInstance_ = nullptr;
    FileIndex& index_;
    FrecencyStore& frecency_;
    IndexManager& indexManager_;
    SearchEngine& searchEngine_;
    AppSettings& settings_;
    LaunchOptions options_;

    HWND hwnd_ = nullptr;
    HICON appIconLarge_ = nullptr;
    HICON appIconSmall_ = nullptr;
    UINT dpi_ = 96;

    std::string windowMode_ = "compact";
    int compactHeightDip_ = 56;
    int compactWidthDip_ = 640;
    bool compactSettingsOpen_ = false;
    bool inSizeMove_ = false;
    bool pendingWebViewLayout_ = false;
    std::atomic<int> modalDepth_{0};
    WindowBounds expandedBounds_;
    bool boundsDirty_ = false;

    std::string currentSystemTheme_ = "dark";
    std::string hotkeyFallbackNotice_;
    bool hotkeyRegistered_ = false;
    uint32_t activeHotkeyMods_ = 0;
    uint32_t activeHotkeyVk_ = 0;
    bool quitting_ = false;
    std::atomic<bool> shuttingDown_{false};
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    bool webviewEnvInitStarted_ = false;
    bool webviewEnvFailed_ = false;
    bool mainWebViewInitStarted_ = false;
    bool webViewReady_ = false;
    bool isSuspended_ = false;
    bool pendingSyncOnShow_ = false;
    bool pendingFrecencyOnShow_ = false;
    std::optional<std::vector<DriveInfo>> pendingDrivesOnShow_;

    UINT taskbarCreatedMsg_ = 0;
    UINT quitMsg_ = 0;
    UINT activateMsg_ = 0;

    TrayIcon trayIcon_;
    IconCache iconCache_;
    std::unique_ptr<IpcBridge> ipcBridge_;
    std::unique_ptr<WidgetWindow> widgetWindow_;

    std::string pendingSearchQuery_;
    std::string pendingSettingsTab_;
    bool pendingSettingsHideOnClose_ = false;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> webviewEnv_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
    Microsoft::WRL::ComPtr<ICoreWebView2_3> webview3_;
    Microsoft::WRL::ComPtr<ICoreWebView2_19> webview19_;
    EventRegistrationToken navStartToken_{};
    EventRegistrationToken resToken_{};
    EventRegistrationToken msgToken_{};
    EventRegistrationToken newWinToken_{};
    EventRegistrationToken navDoneToken_{};
    bool hasNavStartToken_ = false;
    bool hasResToken_ = false;
    bool hasMsgToken_ = false;
    bool hasNewWinToken_ = false;
    bool hasNavDoneToken_ = false;
    std::vector<std::function<void(ICoreWebView2Environment*)>> envWaiters_;

    std::mutex uiQueueMutex_;
    std::deque<std::function<void()>> uiQueue_;

    uint64_t nextResourceToken_ = 1;
    std::unordered_map<uint64_t, PendingWebResource> pendingResources_;

    std::mutex resourceQueueMutex_;
    std::condition_variable resourceQueueCv_;
    std::deque<std::function<void(IWICImagingFactory*)>> resourceQueue_;
    bool resourceStopping_ = false;
    std::thread resourceThread_;
};

}  // namespace searcher
