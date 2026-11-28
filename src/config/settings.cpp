#include "config/settings.hpp"
#include "util/paths.hpp"

#include <algorithm>
#include <cmath>

namespace searcher {

namespace {

std::vector<std::string> readStringArray(const Json& arr) {
    std::vector<std::string> out;
    if (!arr.isArray()) {
        return out;
    }
    for (const auto& item : arr.asArray()) {
        if (item.isString()) {
            out.push_back(item.asString());
        }
    }
    return out;
}

Json toJsonStringArray(const std::vector<std::string>& vec) {
    Json arr = Json::array();
    for (const auto& s : vec) {
        arr.push_back(Json(s));
    }
    return arr;
}

std::vector<std::string> normalizeWidgetSectionOrder(const Json& arr) {
    static const char* const kCanonical[] = { "pinned", "frecent", "recentSearches", "drives" };
    std::vector<std::string> out;
    out.reserve(4);
    if (arr.isArray()) {
        for (const auto& item : arr.asArray()) {
            if (!item.isString()) continue;
            const std::string& val = item.asString();
            bool isValid = false;
            for (const char* key : kCanonical) {
                if (val == key) {
                    isValid = true;
                    break;
                }
            }
            if (isValid && std::find(out.begin(), out.end(), val) == out.end()) {
                out.push_back(val);
            }
        }
    }
    for (const char* key : kCanonical) {
        if (std::find(out.begin(), out.end(), key) == out.end()) {
            out.emplace_back(key);
        }
    }
    return out;
}

int readClampedColumnWidth(const Json& val, int fallback) {
    if (!val.isNumber()) {
        return fallback;
    }
    if (val.isInt()) {
        return static_cast<int>(std::clamp<int64_t>(val.asInt(), 60, 800));
    }
    const double d = val.asDouble(static_cast<double>(fallback));
    if (!std::isfinite(d)) {
        return fallback;
    }
    return static_cast<int>(std::lround(std::clamp(d, 60.0, 800.0)));
}

bool isValidHexColor(std::string_view s) {
    if (s.size() != 7 || s[0] != '#') {
        return false;
    }
    for (size_t i = 1; i < 7; ++i) {
        const char c = s[i];
        const bool isHex = (c >= '0' && c <= '9') ||
                           (c >= 'a' && c <= 'f') ||
                           (c >= 'A' && c <= 'F');
        if (!isHex) {
            return false;
        }
    }
    return true;
}

} // namespace

AppSettings AppSettings::defaults() {
    AppSettings s;
    for (const auto& d : detectFixedDrives()) {
        s.indexedDrives.push_back(d.letter);
    }

    s.filterChips = {
        { "all", "All", "apps", "", true },
        { "folders", "Folders", "folder", "folder:", true },
        { "documents", "Documents", "doc", "ext:pdf;doc;docx;txt;md;rtf;xls;xlsx;csv;ppt;pptx", true },
        { "images", "Images", "image", "ext:png;jpg;jpeg;webp;gif;bmp;svg;ico;heic", true },
        { "videos", "Videos", "video", "ext:mp4;mkv;avi;mov;webm;wmv", true },
        { "audio", "Audio", "audio", "ext:mp3;wav;flac;ogg;m4a;aac", true },
        { "code", "Code", "code", "ext:cpp;hpp;c;h;py;js;ts;tsx;jsx;rs;go;java;cs;json;yaml;yml;toml;html;css;ps1;sh;sql", true },
        { "archives", "Archives", "archive", "ext:zip;7z;rar;tar;gz;xz", true }
    };

    return s;
}

std::wstring AppSettings::defaultFilePath() {
    return getDataDir() + L"\\settings.json";
}

Json AppSettings::toJson() const {
    Json j = Json::object();

    j["hotkeyModifiers"] = Json(hotkeyModifiers);
    j["hotkeyVk"] = Json(hotkeyVk);
    j["hotkeyDisplay"] = Json(hotkeyDisplay);
    j["startMode"] = Json(startMode);
    j["defaultEnterAction"] = Json(defaultEnterAction);
    j["defaultDoubleClickAction"] = Json(defaultDoubleClickAction);
    j["hideAfterAction"] = Json(hideAfterAction);
    j["hideOnBlurCompact"] = Json(hideOnBlurCompact);
    j["runAtStartup"] = Json(runAtStartup);
    j["autoSuspendWebView"] = Json(autoSuspendWebView);

    Json bounds = Json::object();
    bounds["x"] = Json(expandedBounds.x);
    bounds["y"] = Json(expandedBounds.y);
    bounds["width"] = Json(expandedBounds.width);
    bounds["height"] = Json(expandedBounds.height);
    bounds["maximized"] = Json(expandedBounds.maximized);
    j["expandedBounds"] = std::move(bounds);

    j["fuzzyEnabled"] = Json(fuzzyEnabled);
    j["frecencyEnabled"] = Json(frecencyEnabled);
    j["matchFullPathByDefault"] = Json(matchFullPathByDefault);
    j["foldersFirst"] = Json(foldersFirst);
    j["showHiddenFiles"] = Json(showHiddenFiles);
    j["showSystemFiles"] = Json(showSystemFiles);
    j["maxResults"] = Json(maxResults);

    Json hover = Json::object();
    hover["open"] = Json(hoverActions.open);
    hover["reveal"] = Json(hoverActions.reveal);
    hover["copyPath"] = Json(hoverActions.copyPath);
    hover["terminal"] = Json(hoverActions.terminal);
    j["hoverActions"] = std::move(hover);

    j["indexedDrives"] = toJsonStringArray(indexedDrives);
    j["extraFolders"] = toJsonStringArray(extraFolders);
    j["excludedPaths"] = toJsonStringArray(excludedPaths);
    j["excludedDirNames"] = toJsonStringArray(excludedDirNames);
    j["excludeNodeModules"] = Json(excludeNodeModules);
    j["excludeGitDirs"] = Json(excludeGitDirs);
    j["lazyMetadataInNtfs"] = Json(lazyMetadataInNtfs);
    j["backgroundMetadataHydration"] = Json(backgroundMetadataHydration);

    j["theme"] = Json(theme);
    j["accentColor"] = Json(accentColor);
    j["backdrop"] = Json(backdrop);
    j["opacity"] = Json(opacity);
    j["rowDensity"] = Json(rowDensity);
    j["fontSize"] = Json(fontSize);
    j["showIcons"] = Json(showIcons);
    j["showFilterChips"] = Json(showFilterChips);

    Json chips = Json::array();
    for (const auto& c : filterChips) {
        Json cj = Json::object();
        cj["id"] = Json(c.id);
        cj["label"] = Json(c.label);
        cj["icon"] = Json(c.icon);
        cj["query"] = Json(c.query);
        cj["enabled"] = Json(c.enabled);
        chips.push_back(std::move(cj));
    }
    j["filterChips"] = std::move(chips);

    j["showPinnedAndRecent"] = Json(showPinnedAndRecent);
    j["showPreviewPane"] = Json(showPreviewPane);
    j["previewMaxBytes"] = Json(previewMaxBytes);

    Json cols = Json::object();
    cols["path"] = Json(visibleColumns.path);
    cols["size"] = Json(visibleColumns.size);
    cols["modified"] = Json(visibleColumns.modified);
    cols["type"] = Json(visibleColumns.type);
    j["visibleColumns"] = std::move(cols);

    Json colWidths = Json::object();
    colWidths["path"] = Json(columnWidths.path);
    colWidths["size"] = Json(columnWidths.size);
    colWidths["modified"] = Json(columnWidths.modified);
    colWidths["type"] = Json(columnWidths.type);
    j["columnWidths"] = std::move(colWidths);

    j["sidebarCollapsed"] = Json(sidebarCollapsed);
    j["previewCollapsed"] = Json(previewCollapsed);

    j["showShortcutHints"] = Json(showShortcutHints);

    Json pins = Json::array();
    for (const auto& p : pinnedFolders) {
        Json pj = Json::object();
        pj["path"] = Json(p.path);
        pj["label"] = Json(p.label);
        pins.push_back(std::move(pj));
    }
    j["pinnedFolders"] = std::move(pins);
    j["recentSearches"] = toJsonStringArray(recentSearches);

    Json w = Json::object();
    w["enabled"] = Json(widget.enabled);
    w["locked"] = Json(widget.locked);
    w["opacity"] = Json(widget.opacity);

    Json wb = Json::object();
    wb["x"] = Json(widget.bounds.x);
    wb["y"] = Json(widget.bounds.y);
    wb["width"] = Json(widget.bounds.width);
    wb["height"] = Json(widget.bounds.height);
    w["bounds"] = std::move(wb);

    w["sectionOrder"] = toJsonStringArray(widget.sectionOrder);

    Json wv = Json::object();
    wv["pinned"] = Json(widget.sectionVisible.pinned);
    wv["frecent"] = Json(widget.sectionVisible.frecent);
    wv["recentSearches"] = Json(widget.sectionVisible.recentSearches);
    wv["drives"] = Json(widget.sectionVisible.drives);
    w["sectionVisible"] = std::move(wv);

    Json wc = Json::object();
    wc["pinned"] = Json(widget.sectionCollapsed.pinned);
    wc["frecent"] = Json(widget.sectionCollapsed.frecent);
    wc["recentSearches"] = Json(widget.sectionCollapsed.recentSearches);
    wc["drives"] = Json(widget.sectionCollapsed.drives);
    w["sectionCollapsed"] = std::move(wc);

    j["widget"] = std::move(w);
    j["checkUpdatesOnStartup"] = Json(checkUpdatesOnStartup);
    j["dismissedUpdateVersion"] = Json(dismissedUpdateVersion);

    return j;
}

AppSettings AppSettings::fromJson(const Json& j) {
    AppSettings s = AppSettings::defaults();
    if (!j.isObject()) {
        return s;
    }

    if (j.at("hotkeyModifiers").isNumber()) {
        s.hotkeyModifiers = static_cast<uint32_t>(std::max<int64_t>(0, j.at("hotkeyModifiers").asInt()));
    }
    if (j.at("hotkeyVk").isNumber()) {
        s.hotkeyVk = static_cast<uint32_t>(std::max<int64_t>(0, j.at("hotkeyVk").asInt()));
    }
    if (j.at("hotkeyDisplay").isString()) {
        s.hotkeyDisplay = j.at("hotkeyDisplay").asString();
    }
    if (j.at("startMode").isString()) {
        const auto& v = j.at("startMode").asString();
        if (v == "compact" || v == "expanded") s.startMode = v;
    }
    if (j.at("defaultEnterAction").isString()) {
        const auto& v = j.at("defaultEnterAction").asString();
        if (v == "reveal" || v == "open") s.defaultEnterAction = v;
    }
    if (j.at("defaultDoubleClickAction").isString()) {
        const auto& v = j.at("defaultDoubleClickAction").asString();
        if (v == "reveal" || v == "open") s.defaultDoubleClickAction = v;
    }
    if (j.at("hideAfterAction").isBool()) s.hideAfterAction = j.at("hideAfterAction").asBool();
    if (j.at("hideOnBlurCompact").isBool()) s.hideOnBlurCompact = j.at("hideOnBlurCompact").asBool();
    if (j.at("runAtStartup").isBool()) s.runAtStartup = j.at("runAtStartup").asBool();
    if (j.at("autoSuspendWebView").isBool()) s.autoSuspendWebView = j.at("autoSuspendWebView").asBool();

    const Json& b = j.at("expandedBounds");
    if (b.isObject()) {
        if (b.at("x").isNumber()) s.expandedBounds.x = static_cast<int>(b.at("x").asInt());
        if (b.at("y").isNumber()) s.expandedBounds.y = static_cast<int>(b.at("y").asInt());
        if (b.at("width").isNumber()) {
            s.expandedBounds.width = std::clamp(static_cast<int>(b.at("width").asInt()), 480, 7680);
        }
        if (b.at("height").isNumber()) {
            s.expandedBounds.height = std::clamp(static_cast<int>(b.at("height").asInt()), 320, 4320);
        }
        if (b.at("maximized").isBool()) s.expandedBounds.maximized = b.at("maximized").asBool();
    }

    if (j.at("fuzzyEnabled").isBool()) s.fuzzyEnabled = j.at("fuzzyEnabled").asBool();
    if (j.at("frecencyEnabled").isBool()) s.frecencyEnabled = j.at("frecencyEnabled").asBool();
    if (j.at("matchFullPathByDefault").isBool()) s.matchFullPathByDefault = j.at("matchFullPathByDefault").asBool();
    if (j.at("foldersFirst").isBool()) s.foldersFirst = j.at("foldersFirst").asBool();
    if (j.at("showHiddenFiles").isBool()) s.showHiddenFiles = j.at("showHiddenFiles").asBool();
    if (j.at("showSystemFiles").isBool()) s.showSystemFiles = j.at("showSystemFiles").asBool();
    if (j.at("maxResults").isNumber()) {
        s.maxResults = std::clamp(static_cast<int>(j.at("maxResults").asInt()), 20, 5000);
    }

    const Json& h = j.at("hoverActions");
    if (h.isObject()) {
        if (h.at("open").isBool()) s.hoverActions.open = h.at("open").asBool();
        if (h.at("reveal").isBool()) s.hoverActions.reveal = h.at("reveal").asBool();
        if (h.at("copyPath").isBool()) s.hoverActions.copyPath = h.at("copyPath").asBool();
        if (h.at("terminal").isBool()) s.hoverActions.terminal = h.at("terminal").asBool();
    }

    if (j.at("indexedDrives").isArray()) s.indexedDrives = readStringArray(j.at("indexedDrives"));
    if (j.at("extraFolders").isArray()) s.extraFolders = readStringArray(j.at("extraFolders"));
    if (j.at("excludedPaths").isArray()) s.excludedPaths = readStringArray(j.at("excludedPaths"));
    if (j.at("excludedDirNames").isArray()) s.excludedDirNames = readStringArray(j.at("excludedDirNames"));
    if (j.at("excludeNodeModules").isBool()) s.excludeNodeModules = j.at("excludeNodeModules").asBool();
    if (j.at("excludeGitDirs").isBool()) s.excludeGitDirs = j.at("excludeGitDirs").asBool();
    if (j.at("lazyMetadataInNtfs").isBool()) s.lazyMetadataInNtfs = j.at("lazyMetadataInNtfs").asBool();
    if (j.at("backgroundMetadataHydration").isBool()) {
        s.backgroundMetadataHydration = j.at("backgroundMetadataHydration").asBool();
    }

    if (j.at("theme").isString()) {
        const auto& v = j.at("theme").asString();
        if (v == "system" || v == "dark" || v == "light") s.theme = v;
    }
    if (j.at("accentColor").isString()) {
        const std::string& candidate = j.at("accentColor").asString();
        s.accentColor = isValidHexColor(candidate) ? candidate : "#0078D4";
    }
    if (j.at("backdrop").isString()) {
        const auto& v = j.at("backdrop").asString();
        if (v == "solid") {
            s.backdrop = "solid";
        } else if (v == "acrylic" || v == "mica") {
            s.backdrop = "acrylic";
        }
    }
    if (j.at("opacity").isNumber()) {
        double op = j.at("opacity").asDouble(0.94);
        if (op > 1.0) op /= 100.0;
        s.opacity = std::clamp(op, 0.35, 1.0);
    }
    if (j.at("rowDensity").isString()) {
        const auto& v = j.at("rowDensity").asString();
        if (v == "compact" || v == "comfortable" || v == "spacious") s.rowDensity = v;
    }
    if (j.at("fontSize").isNumber()) {
        s.fontSize = std::clamp(static_cast<int>(j.at("fontSize").asInt()), 10, 22);
    }
    if (j.at("showIcons").isBool()) s.showIcons = j.at("showIcons").asBool();
    if (j.at("showFilterChips").isBool()) s.showFilterChips = j.at("showFilterChips").asBool();

    if (j.at("filterChips").isArray()) {
        s.filterChips.clear();
        for (const auto& item : j.at("filterChips").asArray()) {
            if (!item.isObject()) continue;
            CustomFilterChip chip;
            chip.id = item.at("id").asString();
            chip.label = item.at("label").asString();
            chip.icon = item.at("icon").asString();
            chip.query = item.at("query").asString();
            chip.enabled = item.at("enabled").isBool() ? item.at("enabled").asBool() : true;
            if (!chip.label.empty()) {
                if (chip.id.empty()) {
                    chip.id = "chip_" + std::to_string(s.filterChips.size());
                }
                s.filterChips.push_back(std::move(chip));
            }
        }
    }

    if (j.at("showPinnedAndRecent").isBool()) s.showPinnedAndRecent = j.at("showPinnedAndRecent").asBool();
    if (j.at("showPreviewPane").isBool()) s.showPreviewPane = j.at("showPreviewPane").asBool();
    if (j.at("previewMaxBytes").isNumber()) {
        s.previewMaxBytes = std::clamp(static_cast<int>(j.at("previewMaxBytes").asInt()), 1024, 1048576);
    }

    const Json& cols = j.at("visibleColumns");
    if (cols.isObject()) {
        if (cols.at("path").isBool()) s.visibleColumns.path = cols.at("path").asBool();
        if (cols.at("size").isBool()) s.visibleColumns.size = cols.at("size").asBool();
        if (cols.at("modified").isBool()) s.visibleColumns.modified = cols.at("modified").asBool();
        if (cols.at("type").isBool()) s.visibleColumns.type = cols.at("type").asBool();
    }

    const Json& colWidths = j.at("columnWidths");
    if (colWidths.isObject()) {
        s.columnWidths.path = readClampedColumnWidth(colWidths.at("path"), s.columnWidths.path);
        s.columnWidths.size = readClampedColumnWidth(colWidths.at("size"), s.columnWidths.size);
        s.columnWidths.modified = readClampedColumnWidth(colWidths.at("modified"), s.columnWidths.modified);
        s.columnWidths.type = readClampedColumnWidth(colWidths.at("type"), s.columnWidths.type);
    }

    if (j.at("sidebarCollapsed").isBool()) s.sidebarCollapsed = j.at("sidebarCollapsed").asBool();
    if (j.at("previewCollapsed").isBool()) s.previewCollapsed = j.at("previewCollapsed").asBool();

    if (j.at("showShortcutHints").isBool()) s.showShortcutHints = j.at("showShortcutHints").asBool();

    if (j.at("pinnedFolders").isArray()) {
        s.pinnedFolders.clear();
        for (const auto& item : j.at("pinnedFolders").asArray()) {
            if (!item.isObject()) continue;
            PinnedFolder pin;
            pin.path = item.at("path").asString();
            pin.label = item.at("label").asString();
            if (!pin.path.empty()) {
                s.pinnedFolders.push_back(std::move(pin));
            }
        }
    }

    if (j.at("recentSearches").isArray()) {
        s.recentSearches = readStringArray(j.at("recentSearches"));
        if (s.recentSearches.size() > 25) {
            s.recentSearches.resize(25);
        }
    }

    const Json& w = j.at("widget");
    if (w.isObject()) {
        if (w.at("enabled").isBool()) s.widget.enabled = w.at("enabled").asBool();
        if (w.at("locked").isBool()) s.widget.locked = w.at("locked").asBool();
        if (w.at("opacity").isNumber()) {
            double op = w.at("opacity").asDouble(0.85);
            if (op > 1.0) op /= 100.0;
            s.widget.opacity = std::clamp(op, 0.25, 1.0);
        }

        const Json& wb = w.at("bounds");
        if (wb.isObject()) {
            if (wb.at("x").isNumber()) s.widget.bounds.x = static_cast<int>(wb.at("x").asInt());
            if (wb.at("y").isNumber()) s.widget.bounds.y = static_cast<int>(wb.at("y").asInt());
            if (wb.at("width").isNumber()) {
                s.widget.bounds.width = std::clamp(static_cast<int>(wb.at("width").asInt()), 260, 3840);
            }
            if (wb.at("height").isNumber()) {
                s.widget.bounds.height = std::clamp(static_cast<int>(wb.at("height").asInt()), 220, 2160);
            }
        }

        if (w.at("sectionOrder").isArray()) {
            s.widget.sectionOrder = normalizeWidgetSectionOrder(w.at("sectionOrder"));
        }

        const Json& wv = w.at("sectionVisible");
        if (wv.isObject()) {
            if (wv.at("pinned").isBool()) s.widget.sectionVisible.pinned = wv.at("pinned").asBool();
            if (wv.at("frecent").isBool()) s.widget.sectionVisible.frecent = wv.at("frecent").asBool();
            if (wv.at("recentSearches").isBool()) s.widget.sectionVisible.recentSearches = wv.at("recentSearches").asBool();
            if (wv.at("drives").isBool()) s.widget.sectionVisible.drives = wv.at("drives").asBool();
        }

        const Json& wc = w.at("sectionCollapsed");
        if (wc.isObject()) {
            if (wc.at("pinned").isBool()) s.widget.sectionCollapsed.pinned = wc.at("pinned").asBool();
            if (wc.at("frecent").isBool()) s.widget.sectionCollapsed.frecent = wc.at("frecent").asBool();
            if (wc.at("recentSearches").isBool()) s.widget.sectionCollapsed.recentSearches = wc.at("recentSearches").asBool();
            if (wc.at("drives").isBool()) s.widget.sectionCollapsed.drives = wc.at("drives").asBool();
        }
    }

    if (j.at("checkUpdatesOnStartup").isBool()) {
        s.checkUpdatesOnStartup = j.at("checkUpdatesOnStartup").asBool();
    }
    if (j.at("dismissedUpdateVersion").isString()) {
        s.dismissedUpdateVersion = j.at("dismissedUpdateVersion").asString();
    }

    return s;
}

bool AppSettings::saveToDisk(const std::wstring& path) const {
    const std::wstring target = path.empty() ? defaultFilePath() : path;
    return writeFileAtomic(target, toJson().dump(2));
}

AppSettings AppSettings::loadFromDisk(const std::wstring& path) {
    const std::wstring target = path.empty() ? defaultFilePath() : path;
    auto text = readFileText(target);
    if (!text.has_value()) {
        return AppSettings::defaults();
    }
    auto parsed = Json::parse(*text);
    if (!parsed.has_value()) {
        return AppSettings::defaults();
    }
    return AppSettings::fromJson(*parsed);
}

} // namespace searcher
