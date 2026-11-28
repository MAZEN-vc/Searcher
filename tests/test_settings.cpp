#include "config/settings.hpp"
#include "test_runner.hpp"
#include "util/json.hpp"

#include <string>
#include <vector>

using namespace searcher;

TEST_CASE("Default WidgetSettings values") {
    const AppSettings def = AppSettings::defaults();
    EXPECT_TRUE(def.widget.enabled);
    EXPECT_FALSE(def.widget.locked);
    EXPECT_NEAR(def.widget.opacity, 0.85, 1e-9);
    EXPECT_EQ(def.widget.bounds.x, -1);
    EXPECT_EQ(def.widget.bounds.y, -1);
    EXPECT_EQ(def.widget.bounds.width, 360);
    EXPECT_EQ(def.widget.bounds.height, 480);

    const std::vector<std::string> expectedOrder{ "pinned", "frecent", "recentSearches", "drives" };
    EXPECT_TRUE(def.widget.sectionOrder == expectedOrder);

    EXPECT_TRUE(def.widget.sectionVisible.pinned);
    EXPECT_TRUE(def.widget.sectionVisible.frecent);
    EXPECT_TRUE(def.widget.sectionVisible.recentSearches);
    EXPECT_TRUE(def.widget.sectionVisible.drives);

    EXPECT_FALSE(def.widget.sectionCollapsed.pinned);
    EXPECT_FALSE(def.widget.sectionCollapsed.frecent);
    EXPECT_FALSE(def.widget.sectionCollapsed.recentSearches);
    EXPECT_FALSE(def.widget.sectionCollapsed.drives);
}

TEST_CASE("WidgetSettings full JSON round-trip") {
    AppSettings s = AppSettings::defaults();
    s.widget.enabled = false;
    s.widget.locked = true;
    s.widget.opacity = 0.62;
    s.widget.bounds = WidgetBounds{ 1420, 48, 420, 560 };
    s.widget.sectionOrder = { "drives", "recentSearches", "pinned", "frecent" };
    s.widget.sectionVisible.pinned = true;
    s.widget.sectionVisible.frecent = false;
    s.widget.sectionVisible.recentSearches = false;
    s.widget.sectionVisible.drives = true;
    s.widget.sectionCollapsed.pinned = true;
    s.widget.sectionCollapsed.frecent = true;
    s.widget.sectionCollapsed.recentSearches = false;
    s.widget.sectionCollapsed.drives = true;

    const std::string dumped = s.toJson().dump(2);
    std::string err;
    auto parsed = Json::parse(dumped, &err);
    ASSERT_TRUE(parsed.has_value());

    const AppSettings roundTripped = AppSettings::fromJson(*parsed);
    EXPECT_TRUE(roundTripped.widget == s.widget);
}

TEST_CASE("Legacy JSON migration without widget key preserves widget defaults") {
    std::string err;
    auto parsed = Json::parse(R"({
        "theme": "light",
        "accentColor": "#107C10",
        "startMode": "expanded"
    })", &err);
    ASSERT_TRUE(parsed.has_value());

    const AppSettings s = AppSettings::fromJson(*parsed);
    EXPECT_EQ(s.theme, "light");
    EXPECT_EQ(s.accentColor, "#107C10");
    EXPECT_EQ(s.startMode, "expanded");

    const WidgetSettings defaultWidget;
    EXPECT_TRUE(s.widget == defaultWidget);
}

TEST_CASE("WidgetSettings normalizes malformed sectionOrder and clamps opacity and bounds") {
    std::string err;
    auto parsed = Json::parse(R"({
        "widget": {
            "enabled": true,
            "locked": false,
            "opacity": 10,
            "bounds": {
                "x": 100,
                "y": 200,
                "width": 50,
                "height": 9999
            },
            "sectionOrder": ["drives", "invalid_key", "drives", 42, "pinned"]
        }
    })", &err);
    ASSERT_TRUE(parsed.has_value());

    const AppSettings s = AppSettings::fromJson(*parsed);
    EXPECT_NEAR(s.widget.opacity, 0.25, 1e-9);
    EXPECT_EQ(s.widget.bounds.x, 100);
    EXPECT_EQ(s.widget.bounds.y, 200);
    EXPECT_EQ(s.widget.bounds.width, 260);
    EXPECT_EQ(s.widget.bounds.height, 2160);

    const std::vector<std::string> expectedOrder{ "drives", "pinned", "frecent", "recentSearches" };
    EXPECT_TRUE(s.widget.sectionOrder == expectedOrder);

    // Percent opacity (> 1.0) converts to 0..1 and clamps, and empty array restores default order
    auto parsed2 = Json::parse(R"({
        "widget": {
            "opacity": 72,
            "bounds": { "width": 5000, "height": 100 },
            "sectionOrder": []
        }
    })", &err);
    ASSERT_TRUE(parsed2.has_value());
    const AppSettings s2 = AppSettings::fromJson(*parsed2);
    EXPECT_NEAR(s2.widget.opacity, 0.72, 1e-9);
    EXPECT_EQ(s2.widget.bounds.width, 3840);
    EXPECT_EQ(s2.widget.bounds.height, 220);

    const std::vector<std::string> defaultOrder{ "pinned", "frecent", "recentSearches", "drives" };
    EXPECT_TRUE(s2.widget.sectionOrder == defaultOrder);
}

TEST_CASE("Default layout persistence values (columnWidths, sidebarCollapsed, previewCollapsed)") {
    const AppSettings def = AppSettings::defaults();
    EXPECT_EQ(def.columnWidths.path, 280);
    EXPECT_EQ(def.columnWidths.size, 92);
    EXPECT_EQ(def.columnWidths.modified, 146);
    EXPECT_EQ(def.columnWidths.type, 108);
    EXPECT_FALSE(def.sidebarCollapsed);
    EXPECT_FALSE(def.previewCollapsed);
}

TEST_CASE("Layout persistence JSON round-trip") {
    AppSettings s = AppSettings::defaults();
    s.columnWidths = ColumnWidthsConfig{ 360, 120, 210, 155 };
    s.sidebarCollapsed = true;
    s.previewCollapsed = true;

    const std::string dumped = s.toJson().dump(2);
    std::string err;
    auto parsed = Json::parse(dumped, &err);
    ASSERT_TRUE(parsed.has_value());

    const AppSettings roundTripped = AppSettings::fromJson(*parsed);
    EXPECT_TRUE(roundTripped.columnWidths == s.columnWidths);
    EXPECT_TRUE(roundTripped.sidebarCollapsed);
    EXPECT_TRUE(roundTripped.previewCollapsed);
}

TEST_CASE("ColumnWidthsConfig clamps to [60, 800] and preserves legacy defaults") {
    std::string err;
    auto clampedParsed = Json::parse(R"({
        "columnWidths": {
            "path": 10,
            "size": 9999,
            "modified": 60,
            "type": 800
        },
        "sidebarCollapsed": true,
        "previewCollapsed": false
    })", &err);
    ASSERT_TRUE(clampedParsed.has_value());

    const AppSettings clamped = AppSettings::fromJson(*clampedParsed);
    EXPECT_EQ(clamped.columnWidths.path, 60);
    EXPECT_EQ(clamped.columnWidths.size, 800);
    EXPECT_EQ(clamped.columnWidths.modified, 60);
    EXPECT_EQ(clamped.columnWidths.type, 800);
    EXPECT_TRUE(clamped.sidebarCollapsed);
    EXPECT_FALSE(clamped.previewCollapsed);

    auto overflowParsed = Json::parse(R"({
        "columnWidths": {
            "path": -100,
            "size": 10000000000,
            "modified": "invalid",
            "type": 150.6
        }
    })", &err);
    ASSERT_TRUE(overflowParsed.has_value());

    const AppSettings overflow = AppSettings::fromJson(*overflowParsed);
    EXPECT_EQ(overflow.columnWidths.path, 60);
    EXPECT_EQ(overflow.columnWidths.size, 800);
    EXPECT_EQ(overflow.columnWidths.modified, 146);
    EXPECT_EQ(overflow.columnWidths.type, 151);

    auto legacyParsed = Json::parse(R"({
        "theme": "dark"
    })", &err);
    ASSERT_TRUE(legacyParsed.has_value());

    const AppSettings legacy = AppSettings::fromJson(*legacyParsed);
    const ColumnWidthsConfig defaultWidths;
    EXPECT_TRUE(legacy.columnWidths == defaultWidths);
    EXPECT_FALSE(legacy.sidebarCollapsed);
    EXPECT_FALSE(legacy.previewCollapsed);
}

TEST_CASE("Backdrop defaults to acrylic and migrates legacy mica to acrylic") {
    const AppSettings def = AppSettings::defaults();
    EXPECT_EQ(def.backdrop, "acrylic");

    std::string err;
    auto micaParsed = Json::parse(R"({ "backdrop": "mica" })", &err);
    ASSERT_TRUE(micaParsed.has_value());
    EXPECT_EQ(AppSettings::fromJson(*micaParsed).backdrop, "acrylic");

    auto solidParsed = Json::parse(R"({ "backdrop": "solid" })", &err);
    ASSERT_TRUE(solidParsed.has_value());
    EXPECT_EQ(AppSettings::fromJson(*solidParsed).backdrop, "solid");
}

TEST_MAIN()
