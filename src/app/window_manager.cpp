#include "app/window_manager.hpp"

#include "app/window_backdrop.hpp"
#include "app_version.hpp"
#include "shell/preview_provider.hpp"
#include "ui_assets.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <WebView2EnvironmentOptions.h>
#include <wincodec.h>
#include <windowsx.h>
#include <wrl.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <cwchar>
#include <shared_mutex>
#include <vector>

namespace searcher {
namespace {

constexpr wchar_t kWindowClassName[] = L"SearcherMainWindowClass";
constexpr wchar_t kWindowTitle[] = L"Searcher";
constexpr wchar_t kAllowedOriginSlash[] = L"https://searcher.localhost/";
constexpr size_t kAllowedOriginSlashLen = sizeof(kAllowedOriginSlash) / sizeof(wchar_t) - 1;
constexpr char kAppSecurityHeaders[] =
    "Content-Security-Policy: default-src 'self'; img-src 'self' data:; style-src 'self' 'unsafe-inline'; "
    "script-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'\r\n"
    "X-Content-Type-Options: nosniff";
constexpr UINT kAppIconId = 101;

bool isAllowedOriginUrl(LPCWSTR uri) {
    return uri != nullptr && _wcsnicmp(uri, kAllowedOriginSlash, kAllowedOriginSlashLen) == 0;
}

bool tryParseUint64(std::string_view s, uint64_t& out) {
    if (s.empty()) return false;
    uint64_t val = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        return false;
    }
    out = val;
    return true;
}

constexpr UINT WM_APP_UI_TASK = WM_APP + 201;
constexpr UINT WM_APP_START_DRAG = WM_APP + 202;
constexpr UINT WM_APP_QUIT = WM_APP + 203;

constexpr UINT_PTR kSuspendTimerId = 1;
constexpr UINT_PTR kDrivesRefreshTimerId = 2;
constexpr UINT_PTR kResizeCoalesceTimerId = 3;
constexpr int kHotkeyId = 1;

constexpr int kCompactWidthDip = 640;
constexpr int kCompactSettingsWidthDip = 920;
constexpr int kCompactSettingsHeightDip = 650;
constexpr int kMinCompactHeightDip = 56;
constexpr int kMaxCompactHeightDip = 440;
constexpr int kMinExpandedWidthDip = 640;
constexpr int kMinExpandedHeightDip = 420;
constexpr int kExpandedResizeInsetDip = 3;

DWORD windowStyleForMode(const std::string& mode) {
    if (mode == "expanded") {
        return WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    }
    // Omit WS_THICKFRAME and WS_MAXIMIZEBOX in compact mode so Aero Snap cannot maximize the bar on drag
    return WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
}

std::string mimeFromExt(std::string_view path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos) {
        return "application/octet-stream";
    }
    const std::string ext = toLowerUtf8(path.substr(dot));
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".webp") return "image/webp";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".woff2") return "font/woff2";
    return "application/octet-stream";
}

bool tryParseUint32(std::string_view s, uint32_t& out) {
    if (s.empty()) return false;
    uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), val);
    if (ec != std::errc{} || ptr != s.data() + s.size()) {
        return false;
    }
    out = val;
    return true;
}

std::vector<std::pair<std::string, std::string>> parseQueryParams(std::string_view query) {
    std::vector<std::pair<std::string, std::string>> params;
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string_view pair =
            (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        if (eq == std::string_view::npos) {
            params.emplace_back(urlDecode(pair), std::string{});
        } else {
            params.emplace_back(urlDecode(pair.substr(0, eq)), urlDecode(pair.substr(eq + 1)));
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return params;
}

std::string findParam(const std::vector<std::pair<std::string, std::string>>& params, std::string_view key) {
    for (const auto& [k, v] : params) {
        if (k == key) return v;
    }
    return {};
}

bool hasSafeRelativePath(std::string_view rel) {
    if (rel.find("..") != std::string_view::npos) return false;
    if (rel.find(':') != std::string_view::npos) return false;
    return true;
}

}  // namespace

UINT WindowManager::quitWindowMessage() {
    static const UINT msg = RegisterWindowMessageW(L"Searcher_Quit_Msg");
    return msg;
}

UINT WindowManager::activateWindowMessage() {
    static const UINT msg = RegisterWindowMessageW(L"Searcher_Activate_Msg");
    return msg;
}

WindowManager::WindowManager(
    HINSTANCE hInstance,
    FileIndex& index,
    FrecencyStore& frecency,
    IndexManager& indexManager,
    SearchEngine& searchEngine,
    AppSettings& settings,
    LaunchOptions options)
    : hInstance_(hInstance),
      index_(index),
      frecency_(frecency),
      indexManager_(indexManager),
      searchEngine_(searchEngine),
      settings_(settings),
      options_(std::move(options)),
      windowMode_("compact"),
      expandedBounds_(settings.expandedBounds) {
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    quitMsg_ = quitWindowMessage();
    activateMsg_ = activateWindowMessage();
    currentSystemTheme_ = detectSystemTheme();
}

WindowManager::~WindowManager() {
    shutdown();
    if (appIconLarge_ != nullptr) {
        DestroyIcon(appIconLarge_);
        appIconLarge_ = nullptr;
    }
    if (appIconSmall_ != nullptr) {
        DestroyIcon(appIconSmall_);
        appIconSmall_ = nullptr;
    }
}

bool WindowManager::initialize() {
    appIconLarge_ = static_cast<HICON>(LoadImageW(
        hInstance_, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    appIconSmall_ = static_cast<HICON>(LoadImageW(
        hInstance_, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &WindowManager::wndProcSetup;
    wc.hInstance = hInstance_;
    wc.hIcon = appIconLarge_;
    wc.hIconSm = appIconSmall_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kWindowClassName;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const DWORD style = windowStyleForMode(windowMode_);
    const DWORD exStyle = WS_EX_APPWINDOW;

    hwnd_ = CreateWindowExW(
        exStyle,
        kWindowClassName,
        kWindowTitle,
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        kCompactWidthDip,
        kMinCompactHeightDip,
        nullptr,
        nullptr,
        hInstance_,
        this);
    if (hwnd_ == nullptr) {
        return false;
    }

    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) dpi_ = 96;

    // Allow --quit and second-instance activation across elevation boundaries (UIPI)
    ChangeWindowMessageFilterEx(hwnd_, quitMsg_, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd_, activateMsg_, MSGFLT_ALLOW, nullptr);

    ipcBridge_ = std::make_unique<IpcBridge>(
        *this, index_, frecency_, indexManager_, searchEngine_, settings_);

    trayIcon_.create(hwnd_, appIconSmall_ ? appIconSmall_ : appIconLarge_);
    trayIcon_.updateTooltip(index_.activeCount(), true);

    applyDwmAttributes();

    if (windowMode_ == "expanded") {
        positionExpandedWindow();
    } else {
        positionCompactWindow(true);
    }

    registerConfiguredHotkey(
        settings_.hotkeyModifiers, settings_.hotkeyVk, settings_.hotkeyDisplay, true, &hotkeyFallbackNotice_);
    if (!hotkeyFallbackNotice_.empty() && options_.minimized) {
        trayIcon_.showNotification(L"Searcher Hotkey", utf8ToWide(hotkeyFallbackNotice_));
    }

    startResourceWorker();

    widgetWindow_ = std::make_unique<WidgetWindow>(
        hInstance_,
        *this,
        index_,
        frecency_,
        indexManager_,
        searchEngine_,
        settings_,
        iconCache_,
        options_.devUiDir);
    widgetWindow_->initialize();

    indexManager_.setStatusCallback([this](const IndexStatus& st) {
        postToUiThread([this, st]() {
            if (shuttingDown_.load(std::memory_order_acquire)) {
                return;
            }
            const bool busy = (st.state == IndexState::LoadingCache || st.state == IndexState::Indexing);
            trayIcon_.updateTooltip(st.totalItems, busy);
            if (hwnd_ == nullptr || !IsWindowVisible(hwnd_) || isSuspended_ || !webViewReady_) {
                pendingSyncOnShow_ = true;
            } else if (ipcBridge_) {
                ipcBridge_->emitIndexStatus(st);
            }
            if (widgetWindow_) {
                widgetWindow_->emitIndexStatus(st);
            }
        });
    });

    indexManager_.start();

    if (!options_.minimized) {
        initWebView2();
        showWindow();
    } else {
        ShowWindow(hwnd_, SW_HIDE);
    }

    return true;
}

void WindowManager::shutdown() {
    alive_->store(false, std::memory_order_release);
    if (shuttingDown_.exchange(true)) {
        return;
    }

    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kSuspendTimerId);
        KillTimer(hwnd_, kDrivesRefreshTimerId);
        KillTimer(hwnd_, kResizeCoalesceTimerId);
        UnregisterHotKey(hwnd_, kHotkeyId);
    }

    if (widgetWindow_) {
        widgetWindow_->shutdown();
    }

    stopResourceWorker();
    for (auto& [tok, pending] : pendingResources_) {
        (void)tok;
        if (pending.deferral) {
            pending.deferral->Complete();
        }
    }
    pendingResources_.clear();

    trayIcon_.destroy();

    if (ipcBridge_) {
        ipcBridge_->stop();
    }

    settings_.expandedBounds = expandedBounds_;
    settings_.widget.bounds = currentWidgetBounds();
    settings_.saveToDisk();
    boundsDirty_ = false;

    searchEngine_.stop();
    indexManager_.stop();
    widgetWindow_.reset();

    if (webview_) {
        if (hasNavStartToken_) {
            webview_->remove_NavigationStarting(navStartToken_);
            hasNavStartToken_ = false;
        }
        if (hasResToken_) {
            webview_->remove_WebResourceRequested(resToken_);
            hasResToken_ = false;
        }
        if (hasMsgToken_) {
            webview_->remove_WebMessageReceived(msgToken_);
            hasMsgToken_ = false;
        }
        if (hasNewWinToken_) {
            webview_->remove_NewWindowRequested(newWinToken_);
            hasNewWinToken_ = false;
        }
        if (hasNavDoneToken_) {
            webview_->remove_NavigationCompleted(navDoneToken_);
            hasNavDoneToken_ = false;
        }
    }

    if (controller_) {
        controller_->Close();
        controller_.Reset();
    }
    envWaiters_.clear();
    webview19_.Reset();
    webview3_.Reset();
    webview_.Reset();
    webviewEnv_.Reset();

    if (hwnd_ != nullptr && IsWindow(hwnd_)) {
        quitting_ = true;
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void WindowManager::startResourceWorker() {
    if (resourceThread_.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(resourceQueueMutex_);
        resourceStopping_ = false;
    }
    resourceThread_ = std::thread(&WindowManager::resourceLoop, this);
}

void WindowManager::stopResourceWorker() {
    {
        std::lock_guard<std::mutex> lock(resourceQueueMutex_);
        resourceStopping_ = true;
        resourceQueue_.clear();
    }
    resourceQueueCv_.notify_all();
    if (resourceThread_.joinable()) {
        resourceThread_.join();
    }
}

void WindowManager::enqueueResourceTask(std::function<void(IWICImagingFactory*)> fn) {
    {
        std::lock_guard<std::mutex> lock(resourceQueueMutex_);
        if (resourceStopping_) {
            return;
        }
        resourceQueue_.push_back(std::move(fn));
    }
    resourceQueueCv_.notify_one();
}

void WindowManager::resourceLoop() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory;
    if (SUCCEEDED(comHr)) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
    }
    for (;;) {
        std::function<void(IWICImagingFactory*)> task;
        {
            std::unique_lock<std::mutex> lock(resourceQueueMutex_);
            resourceQueueCv_.wait(lock, [this]() {
                return resourceStopping_ || !resourceQueue_.empty();
            });
            if (resourceStopping_ && resourceQueue_.empty()) {
                break;
            }
            task = std::move(resourceQueue_.front());
            resourceQueue_.pop_front();
        }
        if (task && !shuttingDown_.load(std::memory_order_acquire)) {
            task(wicFactory.Get());
        }
    }
    wicFactory.Reset();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

void WindowManager::completeDeferredWebResourceFor(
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
    std::string extraHeaders) {
    auto it = pendingResources.find(token);
    if (it == pendingResources.end()) {
        return;
    }
    PendingWebResource pending = std::move(it->second);
    pendingResources.erase(it);

    if (!shuttingDown.load(std::memory_order_acquire) && env != nullptr && pending.args) {
        Microsoft::WRL::ComPtr<IStream> stream;
        if (data != nullptr && size > 0) {
            stream.Attach(SHCreateMemStream(static_cast<const BYTE*>(data), static_cast<UINT>(size)));
        } else {
            stream.Attach(SHCreateMemStream(nullptr, 0));
        }

        std::string headers = "Content-Type: " + mime +
            "\r\nAccess-Control-Allow-Origin: https://searcher.localhost";
        if (!cacheControl.empty()) {
            headers += "\r\nCache-Control: " + cacheControl;
        }
        if (!extraHeaders.empty()) {
            headers += "\r\n" + extraHeaders;
        }
        const std::wstring headersWide = utf8ToWide(headers);

        Microsoft::WRL::ComPtr<ICoreWebView2WebResourceResponse> resp;
        if (SUCCEEDED(env->CreateWebResourceResponse(
                stream.Get(), status, reason, headersWide.c_str(), &resp)) && resp) {
            pending.args->put_Response(resp.Get());
        }
    }

    if (pending.deferral) {
        pending.deferral->Complete();
    }
}

void WindowManager::postToUiThread(std::function<void()> fn) {
    if (shuttingDown_.load(std::memory_order_acquire) || hwnd_ == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(uiQueueMutex_);
        uiQueue_.push_back(std::move(fn));
    }
    PostMessageW(hwnd_, WM_APP_UI_TASK, 0, 0);
}

void WindowManager::drainUiTasks() {
    std::deque<std::function<void()>> tasks;
    {
        std::lock_guard<std::mutex> lock(uiQueueMutex_);
        tasks.swap(uiQueue_);
    }
    for (auto& fn : tasks) {
        if (fn && !shuttingDown_.load(std::memory_order_acquire)) {
            fn();
        }
    }
}

void WindowManager::sendToWeb(std::string_view jsonMessage) {
    if (!webview_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    std::wstring wide = utf8ToWide(jsonMessage);
    if (!wide.empty()) {
        sendToWebWide(wide);
    }
}

void WindowManager::sendToWebWide(const std::wstring& jsonWide) {
    if (!webview_ || shuttingDown_.load(std::memory_order_acquire) || jsonWide.empty()) {
        return;
    }
    webview_->PostWebMessageAsJson(jsonWide.c_str());
}

WindowBounds WindowManager::currentExpandedBounds() const {
    return expandedBounds_;
}

WidgetBounds WindowManager::currentWidgetBounds() const {
    if (widgetWindow_) {
        return widgetWindow_->currentWidgetBounds();
    }
    return settings_.widget.bounds;
}

void WindowManager::handleWidgetControl(const std::string& op, const Json& payload) {
    if (widgetWindow_) {
        widgetWindow_->handleWidgetControl(op, payload);
    }
}

void WindowManager::onSettingsOrStateMutated(bool frecencyChanged) {
    broadcastStateChange(frecencyChanged);
}

void WindowManager::openSearchInMainWindow(const std::string& query) {
    if (compactSettingsOpen_) {
        compactSettingsOpen_ = false;
        compactWidthDip_ = kCompactWidthDip;
        compactHeightDip_ = kMinCompactHeightDip;
    }
    showWindow();
    if (webViewReady_ && ipcBridge_) {
        ipcBridge_->emitSetSearchQuery(query);
    } else {
        pendingSearchQuery_ = query;
    }
}

void WindowManager::openSettingsTab(const std::string& tab) {
    const bool wasVisible = (hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE && !compactSettingsOpen_);
    compactSettingsOpen_ = true;
    compactWidthDip_ = kCompactSettingsWidthDip;
    compactHeightDip_ = kCompactSettingsHeightDip;
    showWindow();
    if (webViewReady_ && ipcBridge_) {
        ipcBridge_->emitOpenSettings(tab, !wasVisible);
    } else {
        pendingSettingsTab_ = tab;
        pendingSettingsHideOnClose_ = !wasVisible;
    }
}

void WindowManager::broadcastStateChange(bool frecencyChanged) {
    if (ipcBridge_) {
        if (hwnd_ == nullptr || !IsWindowVisible(hwnd_) || isSuspended_ || !webViewReady_) {
            pendingSyncOnShow_ = true;
            if (frecencyChanged) {
                pendingFrecencyOnShow_ = true;
            }
        } else {
            ipcBridge_->emitSettingsChanged(settings_);
            if (frecencyChanged) {
                ipcBridge_->emitFrecencyChanged();
            }
        }
    }
    if (widgetWindow_) {
        widgetWindow_->emitSettingsChanged(settings_);
        if (frecencyChanged) {
            widgetWindow_->emitFrecencyChanged();
        }
    }
}

void WindowManager::toggleDesktopWidget() {
    if (!widgetWindow_) {
        return;
    }
    const bool nextEnabled = !settings_.widget.enabled;
    widgetWindow_->setEnabled(nextEnabled);
    persistSettingsAsync();
    broadcastStateChange(false);
}

bool WindowManager::applySettings(const AppSettings& settings, std::string* hotkeyWarningOut) {
    const uint32_t prevMods = settings_.hotkeyModifiers;
    const uint32_t prevVk = settings_.hotkeyVk;
    const std::string prevDisplay = settings_.hotkeyDisplay;
    const bool hotkeyChanged =
        (settings.hotkeyModifiers != prevMods) ||
        (settings.hotkeyVk != prevVk);

    std::string hkNotice;
    bool hkOk = true;
    if (hotkeyChanged) {
        hkOk = registerConfiguredHotkey(
            settings.hotkeyModifiers, settings.hotkeyVk, settings.hotkeyDisplay, false, &hkNotice);
        if (hkOk) {
            hotkeyFallbackNotice_.clear();
        }
    } else if (!hotkeyRegistered_) {
        if (registerConfiguredHotkey(
                settings.hotkeyModifiers, settings.hotkeyVk, settings.hotkeyDisplay, true, nullptr)) {
            hotkeyFallbackNotice_.clear();
        }
    }
    if (hotkeyWarningOut) {
        *hotkeyWarningOut = hkNotice;
    }

    settings_.theme = settings.theme;
    settings_.backdrop = settings.backdrop;
    settings_.hideOnBlurCompact = settings.hideOnBlurCompact;
    settings_.autoSuspendWebView = settings.autoSuspendWebView;
    if (hkOk) {
        settings_.hotkeyModifiers = settings.hotkeyModifiers;
        settings_.hotkeyVk = settings.hotkeyVk;
        settings_.hotkeyDisplay = settings.hotkeyDisplay;
    } else {
        settings_.hotkeyModifiers = prevMods;
        settings_.hotkeyVk = prevVk;
        settings_.hotkeyDisplay = prevDisplay;
    }

    if (expandedBounds_ != settings.expandedBounds) {
        expandedBounds_ = settings.expandedBounds;
        boundsDirty_ = false;
        if (windowMode_ == "expanded" && hwnd_ != nullptr && IsWindowVisible(hwnd_)) {
            if (expandedBounds_.maximized) {
                ShowWindow(hwnd_, SW_SHOWMAXIMIZED);
            } else {
                if (IsZoomed(hwnd_)) {
                    ShowWindow(hwnd_, SW_RESTORE);
                }
                positionExpandedWindow();
            }
            expandedBounds_ = settings.expandedBounds;
            boundsDirty_ = false;
        }
    }

    applyDwmAttributes();
    if (widgetWindow_) {
        widgetWindow_->applyWidgetSettings(settings);
    }
    return hkOk;
}

void WindowManager::setWindowMode(const std::string& mode) {
    (void)mode;
    windowMode_ = "compact";
}

void WindowManager::resizeCompact(int heightDip) {
    if (windowMode_ != "compact" || hwnd_ == nullptr) {
        return;
    }

    const bool nextSettingsOpen = (heightDip >= 500);
    const int targetWDip = nextSettingsOpen ? kCompactSettingsWidthDip : kCompactWidthDip;
    const int targetHDip = nextSettingsOpen
        ? kCompactSettingsHeightDip
        : std::clamp(heightDip, kMinCompactHeightDip, kMaxCompactHeightDip);

    if (targetHDip == compactHeightDip_ && targetWDip == compactWidthDip_ &&
        nextSettingsOpen == compactSettingsOpen_) {
        return;
    }

    const bool widthChanged = (targetWDip != compactWidthDip_);
    compactSettingsOpen_ = nextSettingsOpen;
    compactWidthDip_ = targetWDip;
    compactHeightDip_ = targetHDip;

    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    int wPx = dipToPx(compactWidthDip_);
    int hPx = dipToPx(compactHeightDip_);

    HMONITOR mon = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    int x = rc.left;
    int y = rc.top;
    if (GetMonitorInfoW(mon, &mi)) {
        const int workW = mi.rcWork.right - mi.rcWork.left;
        const int workH = mi.rcWork.bottom - mi.rcWork.top;
        const int maxWorkWDip = std::max(360, pxToDip(workW) - 32);
        const int maxWorkHDip = std::max(280, pxToDip(workH) - 48);
        wPx = dipToPx(std::min(compactWidthDip_, maxWorkWDip));
        hPx = dipToPx(std::min(compactHeightDip_, maxWorkHDip));

        if (nextSettingsOpen || widthChanged) {
            x = mi.rcWork.left + std::max(0, (workW - wPx) / 2);
            if (nextSettingsOpen) {
                y = mi.rcWork.top + std::max(0, (workH - hPx) / 2);
            } else {
                y = mi.rcWork.top + (workH * 16) / 100;
            }
        }
        if (x + wPx > mi.rcWork.right - 8) {
            x = std::max<int>(mi.rcWork.left + 8, mi.rcWork.right - 8 - wPx);
        }
        if (x < mi.rcWork.left + 8) {
            x = mi.rcWork.left + 8;
        }
        if (y + hPx > mi.rcWork.bottom - 12) {
            y = std::max<int>(mi.rcWork.top + 12, mi.rcWork.bottom - 12 - hPx);
        }
    }

    SetWindowPos(hwnd_, nullptr, x, y, wPx, hPx, SWP_NOZORDER | SWP_NOACTIVATE);
    layoutWebView();
}

void WindowManager::beginModal() {
    modalDepth_.fetch_add(1, std::memory_order_acq_rel);
}

void WindowManager::endModal() {
    int cur = modalDepth_.load(std::memory_order_acquire);
    while (cur > 0 && !modalDepth_.compare_exchange_weak(cur, cur - 1, std::memory_order_acq_rel)) {
    }
}

void WindowManager::handleWindowControl(const std::string& op) {
    if (hwnd_ == nullptr) {
        return;
    }
    if (op == "minimize") {
        ShowWindow(hwnd_, SW_MINIMIZE);
    } else if (op == "maximize") {
        if (windowMode_ == "expanded") {
            if (IsZoomed(hwnd_)) {
                ShowWindow(hwnd_, SW_RESTORE);
                expandedBounds_.maximized = false;
            } else {
                ShowWindow(hwnd_, SW_MAXIMIZE);
                expandedBounds_.maximized = true;
            }
            boundsDirty_ = true;
        }
    } else if (op == "close" || op == "hide") {
        hideWindow();
    } else if (op == "startDrag") {
        PostMessageW(hwnd_, WM_APP_START_DRAG, 0, 0);
    }
}

void WindowManager::requestQuit() {
    if (hwnd_ != nullptr) {
        PostMessageW(hwnd_, WM_APP_QUIT, 0, 0);
    }
}

void WindowManager::persistSettingsAsync() {
    if (ipcBridge_) {
        ipcBridge_->persistSettingsAsync();
    }
}

void WindowManager::setMemoryUsageTarget(bool low) {
    if (!webview19_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    webview19_->put_MemoryUsageTargetLevel(
        low ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
            : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
}

void WindowManager::flushPendingSyncOnShow() {
    if (!webViewReady_ || !ipcBridge_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (pendingSyncOnShow_) {
        pendingSyncOnShow_ = false;
        ipcBridge_->emitIndexStatus(indexManager_.status());
        ipcBridge_->emitSettingsChanged(settings_);
        ipcBridge_->emitSystemThemeChanged(currentSystemTheme_);
    }
    if (pendingFrecencyOnShow_) {
        pendingFrecencyOnShow_ = false;
        ipcBridge_->emitFrecencyChanged();
    }
    if (pendingDrivesOnShow_.has_value()) {
        ipcBridge_->emitDrivesChanged(*pendingDrivesOnShow_);
        pendingDrivesOnShow_.reset();
    }
}

void WindowManager::showWindow() {
    if (hwnd_ == nullptr || quitting_) {
        return;
    }

    cancelSuspendTimer();
    if (webview3_ && isSuspended_) {
        webview3_->Resume();
        isSuspended_ = false;
    }
    setMemoryUsageTarget(false);

    if (windowMode_ == "compact") {
        positionCompactWindow(true);
    } else {
        positionExpandedWindow();
    }

    if (controller_) {
        controller_->put_IsVisible(TRUE);
    }

    const int showCmd = (windowMode_ == "expanded" && expandedBounds_.maximized) ? SW_SHOWMAXIMIZED : SW_SHOW;
    ShowWindow(hwnd_, showCmd);
    SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    BringWindowToTop(hwnd_);

    if (!mainWebViewInitStarted_ || webviewEnvFailed_) {
        webviewEnvFailed_ = false;
        mainWebViewInitStarted_ = false;
        initWebView2();
    }

    layoutWebView();
    if (controller_) {
        controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
    if (webViewReady_) {
        flushPendingSyncOnShow();
        if (ipcBridge_) {
            ipcBridge_->emitWindowShown();
        }
    }
}

void WindowManager::hideWindow() {
    if (hwnd_ == nullptr) {
        return;
    }
    if (windowMode_ == "expanded") {
        captureExpandedBounds();
        if (boundsDirty_) {
            settings_.expandedBounds = expandedBounds_;
            if (ipcBridge_ && !shuttingDown_.load(std::memory_order_acquire)) {
                persistSettingsAsync();
                boundsDirty_ = false;
            }
        }
    }

    compactSettingsOpen_ = false;
    compactWidthDip_ = kCompactWidthDip;
    compactHeightDip_ = kMinCompactHeightDip;

    ShowWindow(hwnd_, SW_HIDE);
    if (controller_) {
        controller_->put_IsVisible(FALSE);
    }
    setMemoryUsageTarget(true);
    scheduleSuspendIfHidden();
}

void WindowManager::toggleWindow() {
    if (hwnd_ == nullptr) {
        return;
    }
    if (IsWindowVisible(hwnd_) && GetForegroundWindow() == hwnd_) {
        hideWindow();
    } else {
        showWindow();
    }
}

void WindowManager::scheduleSuspendIfHidden() {
    if (hwnd_ == nullptr || !settings_.autoSuspendWebView || !webview3_) {
        return;
    }
    if (!IsWindowVisible(hwnd_)) {
        SetTimer(hwnd_, kSuspendTimerId, 10000, nullptr);
    }
}

void WindowManager::cancelSuspendTimer() {
    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kSuspendTimerId);
    }
}

int WindowManager::dipToPx(int dip) const {
    return MulDiv(dip, static_cast<int>(dpi_), 96);
}

int WindowManager::pxToDip(int px) const {
    return MulDiv(px, 96, static_cast<int>(dpi_));
}

HMONITOR WindowManager::monitorUnderCursor() const {
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        return MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY);
    }
    return MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
}

void WindowManager::positionCompactWindow(bool centerOnCursorMonitor) {
    if (hwnd_ == nullptr) {
        return;
    }
    if (IsZoomed(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
    }
    HMONITOR mon = centerOnCursorMonitor
        ? monitorUnderCursor()
        : MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }

    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    const int maxWorkWDip = std::max(360, pxToDip(workW) - 32);
    const int maxWorkHDip = std::max(280, pxToDip(workH) - 48);
    const int baseWDip = compactWidthDip_ > 0 ? compactWidthDip_ : kCompactWidthDip;
    const int baseHDip = std::clamp(compactHeightDip_, kMinCompactHeightDip, kCompactSettingsHeightDip);
    const int wPx = dipToPx(std::min(baseWDip, maxWorkWDip));
    const int hPx = dipToPx(std::min(baseHDip, maxWorkHDip));

    const int x = mi.rcWork.left + std::max(0, (workW - wPx) / 2);
    int y = compactSettingsOpen_
        ? (mi.rcWork.top + std::max(0, (workH - hPx) / 2))
        : (mi.rcWork.top + (workH * 16) / 100);
    if (y + hPx > mi.rcWork.bottom - 12) {
        y = std::max<int>(mi.rcWork.top + 12, mi.rcWork.bottom - 12 - hPx);
    }

    SetWindowPos(hwnd_, nullptr, x, y, wPx, hPx, SWP_NOZORDER | SWP_NOACTIVATE);
}

void WindowManager::positionExpandedWindow() {
    if (hwnd_ == nullptr) {
        return;
    }
    const int wDip = std::max(kMinExpandedWidthDip, expandedBounds_.width);
    const int hDip = std::max(kMinExpandedHeightDip, expandedBounds_.height);
    int wPx = dipToPx(wDip);
    int hPx = dipToPx(hDip);

    bool hasValidPos = false;
    int x = expandedBounds_.x;
    int y = expandedBounds_.y;

    if (x != -1 && y != -1) {
        RECT candidate{x, y, x + wPx, y + hPx};
        HMONITOR mon = MonitorFromRect(&candidate, MONITOR_DEFAULTTONULL);
        if (mon != nullptr) {
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(mon, &mi)) {
                const int workW = mi.rcWork.right - mi.rcWork.left;
                const int workH = mi.rcWork.bottom - mi.rcWork.top;
                wPx = std::min(wPx, workW);
                hPx = std::min(hPx, workH);
                x = std::clamp<int>(x, mi.rcWork.left, mi.rcWork.right - wPx);
                y = std::clamp<int>(y, mi.rcWork.top, mi.rcWork.bottom - hPx);
                hasValidPos = true;
            }
        }
    }

    if (!hasValidPos) {
        HMONITOR mon = monitorUnderCursor();
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(mon, &mi)) {
            const int workW = mi.rcWork.right - mi.rcWork.left;
            const int workH = mi.rcWork.bottom - mi.rcWork.top;
            wPx = std::min(wPx, std::max(dipToPx(kMinExpandedWidthDip), workW - 48));
            hPx = std::min(hPx, std::max(dipToPx(kMinExpandedHeightDip), workH - 48));
            x = mi.rcWork.left + (workW - wPx) / 2;
            y = mi.rcWork.top + (workH - hPx) / 2;
        }
    }

    SetWindowPos(hwnd_, nullptr, x, y, wPx, hPx, SWP_NOZORDER | SWP_NOACTIVATE);
}

void WindowManager::captureExpandedBounds() {
    if (hwnd_ == nullptr || windowMode_ != "expanded" || IsIconic(hwnd_)) {
        return;
    }

    const bool maximized = IsZoomed(hwnd_) != FALSE;
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (GetWindowPlacement(hwnd_, &wp)) {
        const RECT& r = maximized ? wp.rcNormalPosition : wp.rcNormalPosition;
        RECT actual{};
        if (!maximized && GetWindowRect(hwnd_, &actual)) {
            expandedBounds_.x = actual.left;
            expandedBounds_.y = actual.top;
            expandedBounds_.width = std::max(kMinExpandedWidthDip, pxToDip(actual.right - actual.left));
            expandedBounds_.height = std::max(kMinExpandedHeightDip, pxToDip(actual.bottom - actual.top));
        } else {
            expandedBounds_.x = r.left;
            expandedBounds_.y = r.top;
            expandedBounds_.width = std::max(kMinExpandedWidthDip, pxToDip(r.right - r.left));
            expandedBounds_.height = std::max(kMinExpandedHeightDip, pxToDip(r.bottom - r.top));
        }
        expandedBounds_.maximized = maximized;
        boundsDirty_ = true;
    }
}

void WindowManager::applyDwmAttributes(bool draggingOrResizing) {
    if (hwnd_ == nullptr) {
        return;
    }

    bool dark = true;
    if (settings_.theme == "light") {
        dark = false;
    } else if (settings_.theme == "dark") {
        dark = true;
    } else {
        dark = (currentSystemTheme_ != "light");
    }

    BackdropOptions opts{};
    if (settings_.backdrop == "solid") {
        opts.material = BackdropMaterial::None;
    } else {
        opts.material = draggingOrResizing ? BackdropMaterial::BlurBehind : BackdropMaterial::Acrylic;
    }
    opts.darkTheme = dark;
    opts.roundedCorners = true;
    opts.hideNativeBorder = true;
    applyWindowBackdrop(hwnd_, opts);
}

std::string WindowManager::detectSystemTheme() const {
    DWORD val = 0;
    DWORD size = sizeof(val);
    LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &val,
        &size);
    if (st == ERROR_SUCCESS && val == 1) {
        return "light";
    }
    return "dark";
}

bool WindowManager::registerConfiguredHotkey(
    uint32_t mods,
    uint32_t vk,
    const std::string& displayLabel,
    bool allowFallback,
    std::string* noticeOut) {
    if (hwnd_ == nullptr) {
        return false;
    }
    const uint32_t prevMods = activeHotkeyMods_;
    const uint32_t prevVk = activeHotkeyVk_;
    const bool wasRegistered = hotkeyRegistered_;

    UnregisterHotKey(hwnd_, kHotkeyId);
    hotkeyRegistered_ = false;
    activeHotkeyMods_ = 0;
    activeHotkeyVk_ = 0;

    if (mods != 0 && vk != 0) {
        if (RegisterHotKey(hwnd_, kHotkeyId, mods | MOD_NOREPEAT, vk)) {
            hotkeyRegistered_ = true;
            activeHotkeyMods_ = mods;
            activeHotkeyVk_ = vk;
            if (noticeOut) noticeOut->clear();
            return true;
        }
    }

    if (allowFallback) {
        if (RegisterHotKey(hwnd_, kHotkeyId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE)) {
            hotkeyRegistered_ = true;
            activeHotkeyMods_ = MOD_CONTROL | MOD_ALT;
            activeHotkeyVk_ = VK_SPACE;
            if (noticeOut) {
                *noticeOut = displayLabel +
                    " is in use by another app. Temporarily using Ctrl+Alt+Space — customize in Settings.";
            }
            return true;
        }
        if (RegisterHotKey(hwnd_, kHotkeyId, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_SPACE)) {
            hotkeyRegistered_ = true;
            activeHotkeyMods_ = MOD_CONTROL | MOD_SHIFT;
            activeHotkeyVk_ = VK_SPACE;
            if (noticeOut) {
                *noticeOut = displayLabel +
                    " is in use by another app. Temporarily using Ctrl+Shift+Space — customize in Settings.";
            }
            return true;
        }
    } else if (wasRegistered && prevMods != 0 && prevVk != 0) {
        if (RegisterHotKey(hwnd_, kHotkeyId, prevMods | MOD_NOREPEAT, prevVk)) {
            hotkeyRegistered_ = true;
            activeHotkeyMods_ = prevMods;
            activeHotkeyVk_ = prevVk;
        }
    }

    if (noticeOut) {
        *noticeOut = "Could not register hotkey \"" + displayLabel +
            "\" (already in use by another app). Choose a different shortcut in Settings.";
    }
    return false;
}

void WindowManager::requestSharedWebViewEnvironment(std::function<void(ICoreWebView2Environment*)> cb) {
    if (!cb || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (webviewEnv_) {
        cb(webviewEnv_.Get());
        return;
    }
    envWaiters_.push_back(std::move(cb));
    if (!webviewEnvInitStarted_) {
        ensureWebViewEnvironment();
    }
}

void WindowManager::ensureWebViewEnvironment() {
    if (webviewEnvInitStarted_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    webviewEnvInitStarted_ = true;

    SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_BACKGROUND_COLOR", L"00000000");
    const std::wstring userDataDir = getWebView2DataDir();

    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (options) {
        options->put_AllowSingleSignOnUsingOSPrimaryAccount(FALSE);
        options->put_EnableTrackingPrevention(FALSE);
        options->put_AreBrowserExtensionsEnabled(FALSE);
        options->put_AdditionalBrowserArguments(
            L"--disable-background-networking "
            L"--disable-component-update "
            L"--disable-default-apps "
            L"--disable-sync "
            L"--no-default-browser-check "
            L"--no-first-run "
            L"--disable-extensions "
            L"--disable-features=Translate,msEdgeSmartScreen,OptimizationHints,MediaRouter,BackForwardCache,InterestFeedContentSuggestions,AutofillServerCommunication");
    }

    auto envCallback = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this, alive = alive_](HRESULT envHr, ICoreWebView2Environment* env) -> HRESULT {
            if (!alive->load(std::memory_order_acquire)) {
                return S_OK;
            }
            if (FAILED(envHr) || env == nullptr || shuttingDown_.load(std::memory_order_acquire)) {
                webviewEnvInitStarted_ = false;
                webviewEnvFailed_ = true;
                const bool notifyUser = !shuttingDown_.load(std::memory_order_acquire) && mainWebViewInitStarted_;
                mainWebViewInitStarted_ = false;
                envWaiters_.clear();
                if (notifyUser) {
                    beginModal();
                    MessageBoxW(
                        hwnd_,
                        L"Failed to initialize Microsoft Edge WebView2 Runtime. Please ensure WebView2 Runtime is installed.",
                        L"Searcher",
                        MB_ICONERROR | MB_OK);
                    endModal();
                }
                return envHr;
            }

            webviewEnvFailed_ = false;
            webviewEnv_ = env;
            auto waiters = std::move(envWaiters_);
            envWaiters_.clear();
            for (auto& cb : waiters) {
                if (cb && alive->load(std::memory_order_acquire) &&
                    !shuttingDown_.load(std::memory_order_acquire)) {
                    cb(webviewEnv_.Get());
                }
            }
            return S_OK;
        });

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userDataDir.c_str(), options.Get(), envCallback.Get());
    if (FAILED(hr)) {
        webviewEnvInitStarted_ = false;
        webviewEnvFailed_ = true;
        const bool notifyUser = mainWebViewInitStarted_;
        mainWebViewInitStarted_ = false;
        envWaiters_.clear();
        if (notifyUser) {
            beginModal();
            MessageBoxW(
                hwnd_,
                L"Could not start Microsoft Edge WebView2 Runtime.",
                L"Searcher",
                MB_ICONERROR | MB_OK);
            endModal();
        }
    }
}

void WindowManager::initWebView2() {
    if (mainWebViewInitStarted_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    mainWebViewInitStarted_ = true;

    requestSharedWebViewEnvironment([this, alive = alive_](ICoreWebView2Environment* env) {
        if (!alive->load(std::memory_order_acquire) || env == nullptr ||
            shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        auto ctrlCallback = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this, alive](HRESULT ctrlHr, ICoreWebView2Controller* controller) -> HRESULT {
                if (!alive->load(std::memory_order_acquire)) {
                    return S_OK;
                }
                if (FAILED(ctrlHr) || controller == nullptr || shuttingDown_.load(std::memory_order_acquire)) {
                    mainWebViewInitStarted_ = false;
                    return ctrlHr;
                }
                onWebViewCreated(controller);
                return S_OK;
            });
        if (FAILED(env->CreateCoreWebView2Controller(hwnd_, ctrlCallback.Get()))) {
            mainWebViewInitStarted_ = false;
        }
    });
}

void WindowManager::onWebViewCreated(ICoreWebView2Controller* controller) {
    controller_ = controller;
    controller_->get_CoreWebView2(&webview_);
    if (!webview_) {
        return;
    }

    webview_.As(&webview3_);
    webview_.As(&webview19_);

    Microsoft::WRL::ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(controller_.As(&ctrl2)) && ctrl2) {
        COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
        ctrl2->put_DefaultBackgroundColor(transparent);
    }

    Microsoft::WRL::ComPtr<ICoreWebView2Settings> wvSettings;
    if (SUCCEEDED(webview_->get_Settings(&wvSettings)) && wvSettings) {
        wvSettings->put_IsStatusBarEnabled(FALSE);
        wvSettings->put_AreDefaultContextMenusEnabled(FALSE);
        wvSettings->put_IsZoomControlEnabled(FALSE);
        wvSettings->put_IsBuiltInErrorPageEnabled(TRUE);
        wvSettings->put_AreDevToolsEnabled(options_.devUiDir.empty() ? FALSE : TRUE);

        Microsoft::WRL::ComPtr<ICoreWebView2Settings3> wvSettings3;
        if (SUCCEEDED(wvSettings.As(&wvSettings3)) && wvSettings3) {
            wvSettings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        }
    }

    webview_->AddWebResourceRequestedFilter(
        L"https://searcher.localhost/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

    if (SUCCEEDED(webview_->add_NavigationStarting(
            Microsoft::WRL::Callback<ICoreWebView2NavigationStartingEventHandler>(
                [alive = alive_](ICoreWebView2* /*sender*/, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire) || !args) {
                        return S_OK;
                    }
                    LPWSTR uri = nullptr;
                    const HRESULT hr = args->get_Uri(&uri);
                    const bool allowed = (SUCCEEDED(hr) && isAllowedOriginUrl(uri));
                    if (uri != nullptr) {
                        CoTaskMemFree(uri);
                    }
                    if (!allowed) {
                        args->put_Cancel(TRUE);
                    }
                    return S_OK;
                }).Get(),
            &navStartToken_))) {
        hasNavStartToken_ = true;
    }

    if (SUCCEEDED(webview_->add_WebResourceRequested(
            Microsoft::WRL::Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [this, alive = alive_](ICoreWebView2* sender, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire)) {
                        return S_OK;
                    }
                    return handleWebResourceRequested(sender, args);
                }).Get(),
            &resToken_))) {
        hasResToken_ = true;
    }

    if (SUCCEEDED(webview_->add_WebMessageReceived(
            Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [this, alive = alive_](ICoreWebView2* /*sender*/, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire) || !args ||
                        shuttingDown_.load(std::memory_order_acquire)) {
                        return S_OK;
                    }
                    LPWSTR source = nullptr;
                    const HRESULT srcHr = args->get_Source(&source);
                    const bool allowed = (SUCCEEDED(srcHr) && isAllowedOriginUrl(source));
                    if (source != nullptr) {
                        CoTaskMemFree(source);
                    }
                    if (!allowed) {
                        return S_OK;
                    }
                    LPWSTR rawJsonWide = nullptr;
                    if (SUCCEEDED(args->get_WebMessageAsJson(&rawJsonWide)) && rawJsonWide != nullptr) {
                        std::string utf8 = wideToUtf8(rawJsonWide);
                        CoTaskMemFree(rawJsonWide);
                        postToUiThread([this, msg = std::move(utf8)]() {
                            if (ipcBridge_ && !shuttingDown_.load(std::memory_order_acquire)) {
                                ipcBridge_->handleWebMessage(msg);
                            }
                        });
                    }
                    return S_OK;
                }).Get(),
            &msgToken_))) {
        hasMsgToken_ = true;
    }

    if (SUCCEEDED(webview_->add_NewWindowRequested(
            Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2* /*sender*/, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                    if (args) {
                        args->put_Handled(TRUE);
                    }
                    return S_OK;
                }).Get(),
            &newWinToken_))) {
        hasNewWinToken_ = true;
    }

    if (SUCCEEDED(webview_->add_NavigationCompleted(
            Microsoft::WRL::Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [this, alive = alive_](ICoreWebView2* /*sender*/, ICoreWebView2NavigationCompletedEventArgs* /*args*/) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire)) {
                        return S_OK;
                    }
                    webViewReady_ = true;
                    if (IsWindowVisible(hwnd_)) {
                        setMemoryUsageTarget(false);
                        controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
                        flushPendingSyncOnShow();
                    } else {
                        if (controller_) {
                            controller_->put_IsVisible(FALSE);
                        }
                        setMemoryUsageTarget(true);
                        scheduleSuspendIfHidden();
                    }
                    if (!pendingSearchQuery_.empty() && ipcBridge_) {
                        ipcBridge_->emitSetSearchQuery(pendingSearchQuery_);
                        pendingSearchQuery_.clear();
                    }
                    if (!pendingSettingsTab_.empty() && ipcBridge_) {
                        ipcBridge_->emitOpenSettings(pendingSettingsTab_, pendingSettingsHideOnClose_);
                        pendingSettingsTab_.clear();
                        pendingSettingsHideOnClose_ = false;
                    }
                    return S_OK;
                }).Get(),
            &navDoneToken_))) {
        hasNavDoneToken_ = true;
    }

    layoutWebView();
    controller_->put_IsVisible(IsWindowVisible(hwnd_) ? TRUE : FALSE);
    webview_->Navigate(L"https://searcher.localhost/index.html");
}

HRESULT WindowManager::handleWebResourceRequested(
    ICoreWebView2* /*sender*/,
    ICoreWebView2WebResourceRequestedEventArgs* args) {
    return serveWebResource(
        webviewEnv_.Get(),
        args,
        *this,
        pendingResources_,
        nextResourceToken_,
        shuttingDown_);
}

HRESULT WindowManager::serveWebResource(
    ICoreWebView2Environment* env,
    ICoreWebView2WebResourceRequestedEventArgs* args,
    IWindowHost& targetHost,
    std::unordered_map<uint64_t, PendingWebResource>& pendingResources,
    uint64_t& nextToken,
    const std::atomic<bool>& targetShuttingDown) {
    if (!args || !env) {
        return E_POINTER;
    }

    Microsoft::WRL::ComPtr<ICoreWebView2WebResourceRequest> req;
    if (FAILED(args->get_Request(&req)) || !req) {
        return E_FAIL;
    }

    LPWSTR rawUri = nullptr;
    if (FAILED(req->get_Uri(&rawUri)) || rawUri == nullptr) {
        return E_FAIL;
    }
    const std::wstring uriWide(rawUri);
    CoTaskMemFree(rawUri);

    static constexpr wchar_t kOriginPrefix[] = L"https://searcher.localhost";
    static constexpr size_t kOriginLen = sizeof(kOriginPrefix) / sizeof(wchar_t) - 1;
    if (uriWide.size() < kOriginLen || _wcsnicmp(uriWide.c_str(), kOriginPrefix, kOriginLen) != 0) {
        return S_OK;
    }

    std::string relUtf8 = wideToUtf8(std::wstring_view(uriWide).substr(kOriginLen));
    const size_t hashPos = relUtf8.find('#');
    if (hashPos != std::string::npos) {
        relUtf8.resize(hashPos);
    }

    std::string pathPart = relUtf8;
    std::string queryPart;
    const size_t qPos = relUtf8.find('?');
    if (qPos != std::string::npos) {
        pathPart = relUtf8.substr(0, qPos);
        queryPart = relUtf8.substr(qPos + 1);
    }
    if (pathPart.empty() || pathPart == "/") {
        pathPart = "/index.html";
    }

    auto respondBytes = [&](int status, const wchar_t* reason, const void* data, size_t size,
                            const std::string& mime, const std::string& cacheControl,
                            const std::string& extraHeaders = {}) -> HRESULT {
        Microsoft::WRL::ComPtr<IStream> stream;
        if (data != nullptr && size > 0) {
            stream.Attach(SHCreateMemStream(static_cast<const BYTE*>(data), static_cast<UINT>(size)));
        } else {
            stream.Attach(SHCreateMemStream(nullptr, 0));
        }

        std::string headers = "Content-Type: " + mime +
            "\r\nAccess-Control-Allow-Origin: https://searcher.localhost";
        if (!cacheControl.empty()) {
            headers += "\r\nCache-Control: " + cacheControl;
        }
        if (!extraHeaders.empty()) {
            headers += "\r\n" + extraHeaders;
        }
        const std::wstring headersWide = utf8ToWide(headers);

        Microsoft::WRL::ComPtr<ICoreWebView2WebResourceResponse> resp;
        HRESULT hr = env->CreateWebResourceResponse(
            stream.Get(), status, reason, headersWide.c_str(), &resp);
        if (SUCCEEDED(hr) && resp) {
            args->put_Response(resp.Get());
        }
        return S_OK;
    };

    auto respond404 = [&]() -> HRESULT {
        return respondBytes(404, L"Not Found", nullptr, 0, "text/plain; charset=utf-8", "no-store");
    };

    if (pathPart == "/icon") {
        const auto params = parseQueryParams(queryPart);
        uint32_t entryId = 0;
        const bool hasId = tryParseUint32(findParam(params, "id"), entryId);
        std::string ext = toLowerUtf8(findParam(params, "ext"));
        bool isDir = (findParam(params, "dir") == "1");
        const bool large = (findParam(params, "size") == "lg");
        const std::string pathParam = findParam(params, "path");
        std::wstring fullPath = pathParam.empty() ? std::wstring{} : utf8ToWide(pathParam);

        // Only query the index if neither path nor ext was provided by the caller;
        // never overwrite explicit ext/dir with volatile numeric entry IDs.
        if (fullPath.empty() && ext.empty() && hasId) {
            std::shared_lock<std::shared_mutex> lock(index_.mutex);
            const auto& entries = index_.entries();
            if (entryId < entries.size() && !entries[entryId].isDeleted()) {
                fullPath = utf8ToWide(index_.getFullPath(entryId));
                ext = std::string(index_.getLowerExt(entryId));
                isDir = entries[entryId].isDir();
            }
        }

        // Prevent SMB / Net-NTLMv2 leaks by forcing extension-only lookup for UNC paths.
        if (fullPath.starts_with(L"\\\\")) {
            fullPath.clear();
        }

        if (IconPngPtr cached = iconCache_.tryGetCachedIconPng(fullPath, ext, isDir, large)) {
            if (cached->empty()) {
                return respond404();
            }
            return respondBytes(200, L"OK", cached->data(), cached->size(), "image/png", "max-age=3600");
        }

        if (!shuttingDown_.load(std::memory_order_acquire) &&
            !targetShuttingDown.load(std::memory_order_acquire) &&
            resourceThread_.joinable()) {
            Microsoft::WRL::ComPtr<ICoreWebView2Deferral> deferral;
            if (SUCCEEDED(args->GetDeferral(&deferral)) && deferral) {
                const uint64_t token = nextToken++;
                pendingResources.emplace(
                    token,
                    PendingWebResource{Microsoft::WRL::ComPtr<ICoreWebView2WebResourceRequestedEventArgs>(args),
                                       deferral});
                Microsoft::WRL::ComPtr<ICoreWebView2Environment> envRef(env);
                enqueueResourceTask(
                    [this, envRef, &targetHost, &pendingResources, &targetShuttingDown, token,
                     fullPath = std::move(fullPath), ext = std::move(ext), isDir, large](IWICImagingFactory* wicFactory) {
                        IconPngPtr png = iconCache_.getIconPng(fullPath, ext, isDir, large, wicFactory);
                        targetHost.postToUiThread(
                            [envRef, &pendingResources, &targetShuttingDown, token, png = std::move(png)]() {
                                if (!png || png->empty()) {
                                    completeDeferredWebResourceFor(
                                        envRef.Get(), targetShuttingDown, pendingResources,
                                        token, 404, L"Not Found", nullptr, 0, "text/plain; charset=utf-8", "no-store");
                                } else {
                                    completeDeferredWebResourceFor(
                                        envRef.Get(), targetShuttingDown, pendingResources,
                                        token, 200, L"OK", png->data(), png->size(), "image/png", "max-age=3600");
                                }
                            });
                    });
                return S_OK;
            }
        }

        const IconPngPtr png = iconCache_.getIconPng(fullPath, ext, isDir, large);
        if (!png || png->empty()) {
            return respond404();
        }
        return respondBytes(200, L"OK", png->data(), png->size(), "image/png", "max-age=3600");
    }

    if (pathPart == "/preview-image") {
        const auto params = parseQueryParams(queryPart);
        uint32_t entryId = 0;
        if (!tryParseUint32(findParam(params, "id"), entryId)) {
            return respond404();
        }
        const std::string epParam = findParam(params, "ep");
        bool hasExpectedEpoch = false;
        uint64_t expectedEpoch = 0;
        if (!epParam.empty()) {
            if (!tryParseUint64(epParam, expectedEpoch)) {
                return respond404();
            }
            hasExpectedEpoch = true;
            uint64_t currentEpoch = 0;
            {
                std::shared_lock<std::shared_mutex> lock(index_.mutex);
                currentEpoch = index_.epoch();
            }
            if (currentEpoch != expectedEpoch) {
                return respond404();
            }
        }
        static constexpr char kPreviewSecurityHeaders[] =
            "Content-Security-Policy: default-src 'none'; sandbox\r\nX-Content-Type-Options: nosniff";

        if (!shuttingDown_.load(std::memory_order_acquire) &&
            !targetShuttingDown.load(std::memory_order_acquire) &&
            resourceThread_.joinable()) {
            Microsoft::WRL::ComPtr<ICoreWebView2Deferral> deferral;
            if (SUCCEEDED(args->GetDeferral(&deferral)) && deferral) {
                const uint64_t token = nextToken++;
                pendingResources.emplace(
                    token,
                    PendingWebResource{Microsoft::WRL::ComPtr<ICoreWebView2WebResourceRequestedEventArgs>(args),
                                       deferral});
                Microsoft::WRL::ComPtr<ICoreWebView2Environment> envRef(env);
                enqueueResourceTask(
                    [this, envRef, &targetHost, &pendingResources, &targetShuttingDown, token, entryId,
                     hasExpectedEpoch, expectedEpoch](IWICImagingFactory* /*wicFactory*/) {
                        std::optional<std::pair<std::vector<uint8_t>, std::string>> img;
                        bool epochOk = true;
                        if (hasExpectedEpoch) {
                            std::shared_lock<std::shared_mutex> lock(index_.mutex);
                            epochOk = (index_.epoch() == expectedEpoch);
                        }
                        if (epochOk) {
                            img = readImageFileForPreview(index_, entryId);
                        }
                        targetHost.postToUiThread(
                            [envRef, &pendingResources, &targetShuttingDown, token, img = std::move(img)]() mutable {
                                if (!img.has_value()) {
                                    completeDeferredWebResourceFor(
                                        envRef.Get(), targetShuttingDown, pendingResources,
                                        token, 404, L"Not Found", nullptr, 0, "text/plain; charset=utf-8", "no-store");
                                } else {
                                    completeDeferredWebResourceFor(
                                        envRef.Get(), targetShuttingDown, pendingResources,
                                        token, 200, L"OK", img->first.data(), img->first.size(),
                                        std::move(img->second), "no-store", kPreviewSecurityHeaders);
                                }
                            });
                    });
                return S_OK;
            }
        }

        auto img = readImageFileForPreview(index_, entryId);
        if (!img.has_value()) {
            return respond404();
        }
        return respondBytes(
            200, L"OK", img->first.data(), img->first.size(), img->second, "no-store", kPreviewSecurityHeaders);
    }

    if (!options_.devUiDir.empty()) {
        if (!hasSafeRelativePath(pathPart)) {
            return respond404();
        }
        std::wstring diskPath = options_.devUiDir;
        if (!diskPath.empty() && diskPath.back() != L'\\' && diskPath.back() != L'/') {
            diskPath.push_back(L'\\');
        }
        std::string trimmed = pathPart;
        if (!trimmed.empty() && trimmed.front() == '/') {
            trimmed.erase(trimmed.begin());
        }
        for (char& ch : trimmed) {
            if (ch == '/') ch = '\\';
        }
        diskPath += utf8ToWide(trimmed);

        auto fileBytes = readFileBytes(diskPath);
        if (!fileBytes.has_value()) {
            return respond404();
        }
        return respondBytes(
            200, L"OK", fileBytes->data(), fileBytes->size(), mimeFromExt(pathPart), "no-store", kAppSecurityHeaders);
    }

    const EmbeddedAsset* asset = findEmbeddedAsset(pathPart);
    if (asset == nullptr) {
        return respond404();
    }
    return respondBytes(
        200, L"OK", asset->data, asset->size, asset->mimeType, "no-store", kAppSecurityHeaders);
}

void WindowManager::layoutWebView() {
    if (!controller_ || hwnd_ == nullptr) {
        return;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);

    if (windowMode_ == "expanded" && !IsZoomed(hwnd_)) {
        const int inset = dipToPx(kExpandedResizeInsetDip);
        if (rc.right - rc.left > inset * 2 && rc.bottom - rc.top > inset * 2) {
            rc.left += inset;
            rc.top += inset;
            rc.right -= inset;
            rc.bottom -= inset;
        }
    }
    controller_->put_Bounds(rc);
}

LRESULT CALLBACK WindowManager::wndProcSetup(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        auto* self = static_cast<WindowManager*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WindowManager::wndProcThunk));
        self->hwnd_ = hwnd;
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK WindowManager::wndProcThunk(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<WindowManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WindowManager::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == quitMsg_ && quitMsg_ != 0) {
        quitting_ = true;
        shutdown();
        return 0;
    }
    if (msg == activateMsg_ && activateMsg_ != 0) {
        showWindow();
        return 0;
    }
    if (msg == taskbarCreatedMsg_ && taskbarCreatedMsg_ != 0) {
        trayIcon_.recreate();
        trayIcon_.updateTooltip(index_.activeCount(), false);
        return 0;
    }

    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wParam == TRUE && IsZoomed(hwnd_)) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(mon, &mi)) {
                    params->rgrc[0] = mi.rcWork;
                }
            }
            return 0;
        }

        case WM_NCHITTEST: {
            if ((windowMode_ == "expanded" || compactSettingsOpen_) && !IsZoomed(hwnd_)) {
                RECT rc{};
                GetWindowRect(hwnd_, &rc);
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);
                const int border = dipToPx(6);

                const bool left = (x >= rc.left && x < rc.left + border);
                const bool right = (x <= rc.right && x > rc.right - border);
                const bool top = (y >= rc.top && y < rc.top + border);
                const bool bottom = (y <= rc.bottom && y > rc.bottom - border);

                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
                if (top) return HTTOP;
                if (bottom) return HTBOTTOM;
            }
            return HTCLIENT;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (windowMode_ == "expanded" || compactSettingsOpen_) {
                mmi->ptMinTrackSize.x = dipToPx(720);
                mmi->ptMinTrackSize.y = dipToPx(480);
            } else {
                mmi->ptMinTrackSize.x = dipToPx(480);
                mmi->ptMinTrackSize.y = dipToPx(kMinCompactHeightDip);
            }
            return 0;
        }

        case WM_SIZING: {
            if (compactSettingsOpen_ || windowMode_ == "expanded") {
                return TRUE;
            }
            break;
        }

        case WM_SIZE: {
            if (inSizeMove_) {
                if (!pendingWebViewLayout_) {
                    pendingWebViewLayout_ = true;
                    SetTimer(hwnd_, kResizeCoalesceTimerId, 33, nullptr);
                }
            } else {
                layoutWebView();
            }
            if (windowMode_ == "expanded" && (wParam == SIZE_MAXIMIZED || wParam == SIZE_RESTORED)) {
                captureExpandedBounds();
            }
            return 0;
        }

        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc != nullptr) {
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
            return 1;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_ENTERSIZEMOVE: {
            inSizeMove_ = true;
            pendingWebViewLayout_ = false;
            if (settings_.backdrop != "solid") {
                BackdropOptions dragOpts{};
                dragOpts.material = BackdropMaterial::TransparentTint;
                dragOpts.darkTheme = (settings_.theme == "light")
                    ? false
                    : (settings_.theme == "dark" ? true : (currentSystemTheme_ != "light"));
                updateWindowBackdropAccentOnly(hwnd_, dragOpts);
            }
            return 0;
        }

        case WM_EXITSIZEMOVE: {
            inSizeMove_ = false;
            KillTimer(hwnd_, kResizeCoalesceTimerId);
            if (pendingWebViewLayout_) {
                pendingWebViewLayout_ = false;
            }
            layoutWebView();
            if (settings_.backdrop != "solid") {
                BackdropOptions restOpts{};
                restOpts.material = BackdropMaterial::Acrylic;
                restOpts.darkTheme = (settings_.theme == "light")
                    ? false
                    : (settings_.theme == "dark" ? true : (currentSystemTheme_ != "light"));
                updateWindowBackdropAccentOnly(hwnd_, restOpts);
            }
            if (windowMode_ == "expanded") {
                captureExpandedBounds();
                if (boundsDirty_) {
                    settings_.expandedBounds = expandedBounds_;
                    if (ipcBridge_ && !shuttingDown_.load(std::memory_order_acquire)) {
                        persistSettingsAsync();
                        boundsDirty_ = false;
                    }
                }
            }
            return 0;
        }

        case WM_CANCELMODE: {
            inSizeMove_ = false;
            KillTimer(hwnd_, kResizeCoalesceTimerId);
            if (pendingWebViewLayout_) {
                pendingWebViewLayout_ = false;
                layoutWebView();
            }
            if (settings_.backdrop != "solid") {
                BackdropOptions restOpts{};
                restOpts.material = BackdropMaterial::Acrylic;
                restOpts.darkTheme = (settings_.theme == "light")
                    ? false
                    : (settings_.theme == "dark" ? true : (currentSystemTheme_ != "light"));
                updateWindowBackdropAccentOnly(hwnd_, restOpts);
            }
            break;
        }

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            if (dpi_ == 0) dpi_ = 96;
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                SetWindowPos(
                    hwnd_,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            layoutWebView();
            return 0;
        }

        case WM_HOTKEY: {
            if (static_cast<int>(wParam) == kHotkeyId) {
                toggleWindow();
            }
            return 0;
        }

        case WM_ACTIVATE: {
            if (LOWORD(wParam) == WA_INACTIVE &&
                windowMode_ == "compact" &&
                settings_.hideOnBlurCompact &&
                !compactSettingsOpen_ &&
                modalDepth_.load(std::memory_order_acquire) == 0 &&
                IsWindowVisible(hwnd_) &&
                !quitting_) {
                HWND nextHwnd = reinterpret_cast<HWND>(lParam);
                bool ownedOrPopup = false;
                if (nextHwnd != nullptr) {
                    if (GetWindow(nextHwnd, GW_OWNER) == hwnd_ || IsChild(hwnd_, nextHwnd)) {
                        ownedOrPopup = true;
                    } else {
                        const LONG style = GetWindowLongW(nextHwnd, GWL_STYLE);
                        if ((style & WS_POPUP) != 0 && (style & WS_CAPTION) == 0) {
                            wchar_t cls[64]{};
                            GetClassNameW(nextHwnd, cls, 64);
                            if (wcsncmp(cls, L"Chrome_WidgetWin", 16) == 0) {
                                ownedOrPopup = true;
                            }
                        }
                    }
                }
                if (!ownedOrPopup) {
                    hideWindow();
                }
            }
            return 0;
        }

        case WM_TIMER: {
            if (wParam == kSuspendTimerId) {
                KillTimer(hwnd_, kSuspendTimerId);
                if (!IsWindowVisible(hwnd_) && settings_.autoSuspendWebView && webview3_ && !isSuspended_) {
                    webview3_->TrySuspend(
                        Microsoft::WRL::Callback<ICoreWebView2TrySuspendCompletedHandler>(
                            [this, alive = alive_](HRESULT hr, BOOL succeeded) -> HRESULT {
                                if (!alive->load(std::memory_order_acquire)) {
                                    return S_OK;
                                }
                                if (SUCCEEDED(hr) && succeeded) {
                                    if (shuttingDown_.load(std::memory_order_acquire) ||
                                        (hwnd_ != nullptr && IsWindowVisible(hwnd_))) {
                                        if (webview3_) {
                                            webview3_->Resume();
                                        }
                                        isSuspended_ = false;
                                    } else {
                                        isSuspended_ = true;
                                    }
                                }
                                return S_OK;
                            }).Get());
                }
            } else if (wParam == kDrivesRefreshTimerId) {
                KillTimer(hwnd_, kDrivesRefreshTimerId);
                if (!shuttingDown_.load(std::memory_order_acquire)) {
                    enqueueResourceTask([this](IWICImagingFactory* /*wicFactory*/) {
                        auto drives = detectFixedDrives();
                        postToUiThread([this, drives = std::move(drives)]() {
                            if (shuttingDown_.load(std::memory_order_acquire)) {
                                return;
                            }
                            if (ipcBridge_) {
                                if (hwnd_ == nullptr || !IsWindowVisible(hwnd_) || isSuspended_ || !webViewReady_) {
                                    pendingSyncOnShow_ = true;
                                    pendingDrivesOnShow_ = drives;
                                } else {
                                    ipcBridge_->emitDrivesChanged(drives);
                                }
                            }
                            if (widgetWindow_) {
                                widgetWindow_->emitDrivesChanged(drives);
                            }
                        });
                    });
                }
            } else if (wParam == kResizeCoalesceTimerId) {
                KillTimer(hwnd_, kResizeCoalesceTimerId);
                if (pendingWebViewLayout_) {
                    pendingWebViewLayout_ = false;
                    layoutWebView();
                }
            }
            return 0;
        }

        case WM_DEVICECHANGE: {
            if (wParam == DBT_DEVICEARRIVAL ||
                wParam == DBT_DEVICEREMOVECOMPLETE ||
                wParam == DBT_DEVNODES_CHANGED) {
                if (hwnd_ != nullptr && !shuttingDown_.load(std::memory_order_acquire)) {
                    SetTimer(hwnd_, kDrivesRefreshTimerId, 800, nullptr);
                }
            }
            return TRUE;
        }

        case WM_SETTINGCHANGE: {
            if (lParam == 0 || wcscmp(reinterpret_cast<LPCWSTR>(lParam), L"ImmersiveColorSet") == 0) {
                const std::string detected = detectSystemTheme();
                if (detected != currentSystemTheme_) {
                    currentSystemTheme_ = detected;
                    applyDwmAttributes();
                    if (ipcBridge_) {
                        if (!IsWindowVisible(hwnd_) || isSuspended_ || !webViewReady_) {
                            pendingSyncOnShow_ = true;
                        } else {
                            ipcBridge_->emitSystemThemeChanged(detected);
                        }
                    }
                    if (widgetWindow_) {
                        widgetWindow_->updateSystemTheme(detected);
                    }
                }
            }
            return 0;
        }

        case WM_APP_TRAY: {
            const UINT mouseMsg = LOWORD(lParam);
            if (mouseMsg == WM_LBUTTONUP || mouseMsg == WM_LBUTTONDBLCLK) {
                toggleWindow();
            } else if (mouseMsg == WM_RBUTTONUP || mouseMsg == WM_CONTEXTMENU) {
                trayIcon_.showContextMenu(
                    hwnd_,
                    IsWindowVisible(hwnd_) != FALSE,
                    widgetWindow_ ? widgetWindow_->isWidgetVisible() : settings_.widget.enabled);
            }
            return 0;
        }

        case WM_COMMAND: {
            const UINT cmd = LOWORD(wParam);
            if (cmd == IDM_TRAY_SHOW) {
                toggleWindow();
            } else if (cmd == IDM_TRAY_TOGGLE_WIDGET) {
                toggleDesktopWidget();
            } else if (cmd == IDM_TRAY_REBUILD) {
                if (ipcBridge_) {
                    ipcBridge_->triggerIndexRebuildAsync();
                } else {
                    indexManager_.rebuild();
                }
            } else if (cmd == IDM_TRAY_SETTINGS) {
                openSettingsTab("general");
            } else if (cmd == IDM_TRAY_QUIT) {
                quitting_ = true;
                shutdown();
            }
            return 0;
        }

        case WM_APP_UI_TASK: {
            drainUiTasks();
            return 0;
        }

        case WM_APP_START_DRAG: {
            if (hwnd_ != nullptr && !IsZoomed(hwnd_) &&
                (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
                ReleaseCapture();
                SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
            return 0;
        }

        case WM_APP_QUIT: {
            quitting_ = true;
            shutdown();
            return 0;
        }

        case WM_CLOSE: {
            if (quitting_) {
                shutdown();
                return 0;
            }
            hideWindow();
            return 0;
        }

        case WM_QUERYENDSESSION:
            return TRUE;

        case WM_ENDSESSION: {
            if (wParam == TRUE) {
                if (windowMode_ == "expanded") {
                    captureExpandedBounds();
                }
                settings_.expandedBounds = expandedBounds_;
                settings_.widget.bounds = currentWidgetBounds();
                settings_.saveToDisk();
                frecency_.save();
                indexManager_.flushCacheNow();
            }
            return 0;
        }

        case WM_DESTROY: {
            trayIcon_.destroy();
            PostQuitMessage(0);
            return 0;
        }

        default:
            break;
    }

    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace searcher
