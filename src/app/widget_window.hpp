#pragma once

#include "app/alignment_guide_overlay.hpp"
#include "app/alignment_guides.hpp"
#include "app/ipc_bridge.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/file_index.hpp"
#include "index/index_manager.hpp"
#include "search/search_engine.hpp"
#include "shell/icon_cache.hpp"
#include "util/paths.hpp"

#include <windows.h>
#include <wrl/client.h>
#include <WebView2.h>

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace searcher {

class WindowManager;

struct PendingWebResource {
    Microsoft::WRL::ComPtr<ICoreWebView2WebResourceRequestedEventArgs> args;
    Microsoft::WRL::ComPtr<ICoreWebView2Deferral> deferral;
};

class WidgetWindow : public IWindowHost {
public:
    WidgetWindow(
        HINSTANCE hInstance,
        WindowManager& mainHost,
        FileIndex& index,
        FrecencyStore& frecency,
        IndexManager& indexManager,
        SearchEngine& searchEngine,
        AppSettings& settings,
        IconCache& iconCache,
        std::wstring devUiDir);
    ~WidgetWindow() override;

    WidgetWindow(const WidgetWindow&) = delete;
    WidgetWindow& operator=(const WidgetWindow&) = delete;

    bool initialize();
    void shutdown();

    void setEnabled(bool enabled);
    void applyWidgetSettings(const AppSettings& next);
    void updateSystemTheme(const std::string& theme);
    void emitIndexStatus(const IndexStatus& st);
    void emitSettingsChanged(const AppSettings& settings);
    void emitFrecencyChanged();
    void emitDrivesChanged(const std::vector<DriveInfo>& drives);
    bool isWidgetVisible() const;

    // IWindowHost
    HWND hwnd() const override { return hwnd_; }
    void postToUiThread(std::function<void()> fn) override;
    void sendToWeb(std::string_view jsonMessage) override;
    void sendToWebWide(const std::wstring& jsonWide) override;

    std::string systemTheme() const override;
    std::string windowMode() const override { return "widget"; }
    std::string hotkeyFallbackNotice() const override { return {}; }
    WindowBounds currentExpandedBounds() const override;

    bool isWidgetHost() const override { return true; }
    WidgetBounds currentWidgetBounds() const override { return widgetBounds_; }
    void handleWidgetControl(const std::string& op, const Json& payload) override;
    void onSettingsOrStateMutated(bool frecencyChanged = false) override;

    bool applySettings(const AppSettings& settings, std::string* hotkeyWarningOut) override;
    void setWindowMode(const std::string& mode) override { (void)mode; }
    void resizeCompact(int heightDip) override { (void)heightDip; }
    void handleWindowControl(const std::string& op) override;
    void beginModal() override {}
    void endModal() override {}
    void requestQuit() override;
    void persistSettingsAsync() override;

private:
    static LRESULT CALLBACK wndProcSetup(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK wndProcThunk(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void CALLBACK winEventProc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG idObject,
        LONG idChild,
        DWORD eventThread,
        DWORD eventTime);

    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void initWebView2();
    void onWebViewCreated(ICoreWebView2Controller* controller);
    HRESULT handleWebResourceRequested(ICoreWebView2* sender, ICoreWebView2WebResourceRequestedEventArgs* args);
    void layoutWebView();
    void drainUiTasks();

    void applyDwmAttributes(bool draggingOrResizing = false);
    int dipToPx(int dip) const;
    int pxToDip(int px) const;

    void installForegroundHook();
    void removeForegroundHook();
    void setMemoryUsageTarget(bool low);
    void scheduleIdleLowMemory();
    void cancelIdleLowMemory();
    void scheduleSuspendIfHidden();
    void cancelSuspendTimer();
    void flushPendingSyncOnShow();

    HWND computeDesktopInsertAfter() const;
    void enforceDesktopZOrder();
    void onForegroundChanged();

    void positionWidgetWindow();
    void captureWidgetBounds();
    void showWidget();
    void hideWidget();
    bool isDarkTheme() const;
    void collectPeerWidgetRects();

    HINSTANCE hInstance_ = nullptr;
    WindowManager& mainHost_;
    FileIndex& index_;
    FrecencyStore& frecency_;
    IndexManager& indexManager_;
    SearchEngine& searchEngine_;
    AppSettings& settings_;
    IconCache& iconCache_;
    std::wstring devUiDir_;

    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    HWINEVENTHOOK fgHook_ = nullptr;

    WidgetBounds widgetBounds_;
    std::string currentSystemTheme_ = "dark";
    bool inZOrderEnforcement_ = false;
    bool inSizeMove_ = false;
    bool isMouseSizeMove_ = false;
    bool isResizingMove_ = false;
    bool pendingWebViewLayout_ = false;
    bool hasMovedDuringDrag_ = false;
    RECT dragStartRect_{};
    POINT dragStartCursor_{};
    std::vector<SnapRect> dragPeerRects_;
    AlignmentGuideOverlay alignmentOverlay_;
    bool webviewInitStarted_ = false;
    bool webViewReady_ = false;
    bool isSuspended_ = false;
    bool pendingSyncOnShow_ = false;
    bool pendingFrecencyOnShow_ = false;
    std::optional<std::vector<DriveInfo>> pendingDrivesOnShow_;
    bool quitting_ = false;
    std::atomic<bool> shuttingDown_{false};
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

    std::unique_ptr<IpcBridge> ipcBridge_;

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

    std::mutex uiQueueMutex_;
    std::deque<std::function<void()>> uiQueue_;

    uint64_t nextResourceToken_ = 1;
    std::unordered_map<uint64_t, PendingWebResource> pendingResources_;
};

}  // namespace searcher
