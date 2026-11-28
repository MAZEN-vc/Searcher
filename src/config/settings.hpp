#pragma once

#include "util/json.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace searcher {

struct CustomFilterChip {
    std::string id;
    std::string label;
    std::string icon;
    std::string query;
    bool enabled = true;

    bool operator==(const CustomFilterChip&) const = default;
};

struct PinnedFolder {
    std::string path;
    std::string label;

    bool operator==(const PinnedFolder&) const = default;
};

struct HoverActionsConfig {
    bool open = true;
    bool reveal = true;
    bool copyPath = true;
    bool terminal = true;

    bool operator==(const HoverActionsConfig&) const = default;
};

struct VisibleColumnsConfig {
    bool path = true;
    bool size = true;
    bool modified = true;
    bool type = true;

    bool operator==(const VisibleColumnsConfig&) const = default;
};

struct ColumnWidthsConfig {
    int path = 280;
    int size = 92;
    int modified = 146;
    int type = 108;

    bool operator==(const ColumnWidthsConfig&) const = default;
};

struct WindowBounds {
    int x = -1;
    int y = -1;
    int width = 980;
    int height = 640;
    bool maximized = false;

    bool operator==(const WindowBounds&) const = default;
};

struct WidgetSectionVis {
    bool pinned = true;
    bool frecent = true;
    bool recentSearches = true;
    bool drives = true;

    bool operator==(const WidgetSectionVis&) const = default;
};

struct WidgetSectionCollapsed {
    bool pinned = false;
    bool frecent = false;
    bool recentSearches = false;
    bool drives = false;

    bool operator==(const WidgetSectionCollapsed&) const = default;
};

struct WidgetBounds {
    int x = -1;
    int y = -1;
    int width = 360;
    int height = 480;

    bool operator==(const WidgetBounds&) const = default;
};

struct WidgetSettings {
    bool enabled = true;
    bool locked = false;
    double opacity = 0.85;
    WidgetBounds bounds;
    std::vector<std::string> sectionOrder = { "pinned", "frecent", "recentSearches", "drives" };
    WidgetSectionVis sectionVisible;
    WidgetSectionCollapsed sectionCollapsed;

    bool operator==(const WidgetSettings&) const = default;
};

struct AppSettings {
    // General & Window
    uint32_t hotkeyModifiers = 0x0001; // MOD_ALT
    uint32_t hotkeyVk = 0x20;          // VK_SPACE
    std::string hotkeyDisplay = "Alt+Space";
    std::string startMode = "compact"; // "compact" | "expanded"
    std::string defaultEnterAction = "reveal";
    std::string defaultDoubleClickAction = "reveal";
    bool hideAfterAction = true;
    bool hideOnBlurCompact = true;
    bool runAtStartup = false;
    bool autoSuspendWebView = true;
    WindowBounds expandedBounds;

    // Search
    bool fuzzyEnabled = true;
    bool frecencyEnabled = true;
    bool matchFullPathByDefault = false;
    bool foldersFirst = true;
    bool showHiddenFiles = false;
    bool showSystemFiles = false;
    int maxResults = 500;
    HoverActionsConfig hoverActions;

    // Indexing & Drives
    std::vector<std::string> indexedDrives;
    std::vector<std::string> extraFolders;
    std::vector<std::string> excludedPaths;
    std::vector<std::string> excludedDirNames = {
        "$Recycle.Bin",
        "System Volume Information",
        "WinSxS",
        "Temp",
        "$WinREAgent",
        "Config.Msi",
        "__pycache__",
        ".nuget",
        ".vs",
        "CMakeFiles",
        "EBWebView",
        "GPUCache",
        "Code Cache",
        "DawnCache",
        "Crashpad"
    };
    bool excludeNodeModules = true;
    bool excludeGitDirs = true;
    bool lazyMetadataInNtfs = true;
    bool backgroundMetadataHydration = true;

    // Appearance & UI
    std::string theme = "system"; // "system" | "dark" | "light"
    std::string accentColor = "#0078D4";
    std::string backdrop = "acrylic"; // "acrylic" | "solid"
    double opacity = 0.94;
    std::string rowDensity = "comfortable"; // "compact" | "comfortable" | "spacious"
    int fontSize = 13;
    bool showIcons = true;
    bool showFilterChips = true;
    std::vector<CustomFilterChip> filterChips;
    bool showPinnedAndRecent = true;
    bool showPreviewPane = true;
    int previewMaxBytes = 65536;
    VisibleColumnsConfig visibleColumns;
    ColumnWidthsConfig columnWidths;
    bool sidebarCollapsed = false;
    bool previewCollapsed = false;
    bool showShortcutHints = true;

    // User state
    std::vector<PinnedFolder> pinnedFolders;
    std::vector<std::string> recentSearches;

    // Desktop Widget
    WidgetSettings widget;

    // Updates
    bool checkUpdatesOnStartup = true;
    std::string dismissedUpdateVersion;

    bool operator==(const AppSettings&) const = default;

    static AppSettings defaults();
    static std::wstring defaultFilePath();

    Json toJson() const;
    static AppSettings fromJson(const Json& j);

    bool saveToDisk(const std::wstring& path = L"") const;
    static AppSettings loadFromDisk(const std::wstring& path = L"");
};

} // namespace searcher
