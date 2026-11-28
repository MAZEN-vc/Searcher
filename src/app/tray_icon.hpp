#pragma once

#include <windows.h>

#include <cstddef>
#include <string>

namespace searcher {

inline constexpr UINT WM_APP_TRAY = WM_APP + 101;

inline constexpr UINT IDM_TRAY_SHOW = 40001;
inline constexpr UINT IDM_TRAY_REBUILD = 40003;
inline constexpr UINT IDM_TRAY_SETTINGS = 40004;
inline constexpr UINT IDM_TRAY_QUIT = 40005;
inline constexpr UINT IDM_TRAY_TOGGLE_WIDGET = 40006;

class TrayIcon {
public:
    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create(HWND hwnd, HICON icon);
    void destroy();
    void recreate();

    void updateTooltip(size_t indexedCount, bool indexing, const std::wstring& note = {});
    void showNotification(const std::wstring& title, const std::wstring& message);
    void showContextMenu(HWND hwnd, bool windowVisible, bool widgetVisible);

    bool isCreated() const { return created_; }

private:
    static std::wstring formatCount(size_t n);
    void applyTooltip();

    HWND hwnd_ = nullptr;
    HICON icon_ = nullptr;
    bool created_ = false;
    std::wstring tooltip_ = L"Searcher";
};

}  // namespace searcher
