#include "test_runner.hpp"
#include "search/fuzzy_matcher.hpp"
#include "search/query_parser.hpp"
#include "util/utf8.hpp"

#include <chrono>
#include <string>

using namespace searcher;

namespace {

QueryTerm makeTerm(const std::string& raw, bool isQuoted = false) {
    QueryTerm t;
    t.raw = raw;
    t.lower = toLowerUtf8(raw);
    t.isQuoted = isQuoted;
    t.hasWildcard = !isQuoted && (raw.find('*') != std::string::npos ||
                                  raw.find('?') != std::string::npos);
    t.isPathQuery = (raw.find('\\') != std::string::npos || raw.find('/') != std::string::npos);
    return t;
}

}  // namespace

TEST_CASE("FuzzyMatcher wildcardMatch basic and UTF-8") {
    EXPECT_TRUE(wildcardMatch("readme.md", "*.md"));
    EXPECT_TRUE(wildcardMatch("readme.md", "read*"));
    EXPECT_TRUE(wildcardMatch("readme.md", "read??.md"));
    EXPECT_FALSE(wildcardMatch("readme.md", "read?.md"));
    EXPECT_TRUE(wildcardMatch("anything.txt", "*"));
    EXPECT_FALSE(wildcardMatch("readme.txt", "*.md"));

    // '?' must match a single multi-byte UTF-8 codepoint
    EXPECT_TRUE(wildcardMatch("caf\xC3\xA9.txt", "caf?.txt"));
    EXPECT_FALSE(wildcardMatch("caf\xC3\xA9.txt", "caf??.txt"));
}

TEST_CASE("FuzzyMatcher multi-tier scoring hierarchy") {
    QueryTerm term = makeTerm("search");

    auto exactFull = matchName("search", "Search", term, true);
    auto exactStem = matchName("search.cpp", "Search.cpp", term, true);
    auto prefix = matchName("search_engine.cpp", "Search_Engine.cpp", term, true);
    auto sepBoundary = matchName("my_search_tool.cpp", "my_search_tool.cpp", term, true);
    auto camelBoundary = matchName("mysearchengine.cpp", "mySearchEngine.cpp", term, true);
    auto plainSub = matchName("research.cpp", "research.cpp", term, true);
    auto fuzzy = matchName("s_e_a_r_c_h.txt", "s_e_a_r_c_h.txt", term, true);

    QueryTerm wcTerm = makeTerm("*search*");
    auto wildcard = matchName("mysearch.cpp", "mysearch.cpp", wcTerm, true);

    ASSERT_TRUE(exactFull.matched);
    ASSERT_TRUE(exactStem.matched);
    ASSERT_TRUE(prefix.matched);
    ASSERT_TRUE(sepBoundary.matched);
    ASSERT_TRUE(camelBoundary.matched);
    ASSERT_TRUE(wildcard.matched);
    ASSERT_TRUE(plainSub.matched);
    ASSERT_TRUE(fuzzy.matched);

    EXPECT_GE(exactFull.score, 1000);
    EXPECT_GE(exactStem.score, 1000);
    EXPECT_GE(exactFull.score, exactStem.score);
    EXPECT_GT(exactStem.score, prefix.score);
    EXPECT_GE(prefix.score, 600);
    EXPECT_GT(prefix.score, sepBoundary.score);
    EXPECT_GE(sepBoundary.score, 400);
    EXPECT_GE(camelBoundary.score, 400);
    EXPECT_GT(sepBoundary.score, wildcard.score);
    EXPECT_EQ(wildcard.score, 300);
    EXPECT_GT(wildcard.score, plainSub.score);
    EXPECT_GE(plainSub.score, 250);
    EXPECT_GT(plainSub.score, fuzzy.score);
    EXPECT_GE(fuzzy.score, 50);
    EXPECT_LE(fuzzy.score, 180);
}

TEST_CASE("FuzzyMatcher transposition and typo tolerance") {
    // Transposition (queries >= 4 chars)
    QueryTerm transp = makeTerm("serach");
    auto transpHit = matchName("search_engine.cpp", "Search_Engine.cpp", transp, true);
    ASSERT_TRUE(transpHit.matched);
    EXPECT_GE(transpHit.score, 50);
    EXPECT_LE(transpHit.score, 180);
    ASSERT_EQ(transpHit.spans.size(), size_t{1});
    EXPECT_EQ(transpHit.spans[0].start, uint16_t{0});
    EXPECT_EQ(transpHit.spans[0].len, uint16_t{6});

    // 1-char substitution
    QueryTerm subst = makeTerm("cinfig");
    auto substHit = matchName("config.json", "config.json", subst, true);
    ASSERT_TRUE(substHit.matched);
    EXPECT_GE(substHit.score, 50);
    EXPECT_LE(substHit.score, 180);

    // 1 extra char in query
    QueryTerm extra = makeTerm("searrch");
    auto extraHit = matchName("search.txt", "search.txt", extra, true);
    ASSERT_TRUE(extraHit.matched);
    EXPECT_GE(extraHit.score, 50);
    EXPECT_LE(extraHit.score, 180);

    // Disabled when fuzzyEnabled == false
    EXPECT_FALSE(matchName("search_engine.cpp", "Search_Engine.cpp", transp, false).matched);

    // Short queries (< 4 chars) must not trigger typo tolerance
    QueryTerm shortQ = makeTerm("abc");
    EXPECT_FALSE(matchName("axc.txt", "axc.txt", shortQ, true).matched);

    // Quoted terms must not fuzzy match
    QueryTerm quotedQ = makeTerm("srch", true);
    EXPECT_FALSE(matchName("search.txt", "search.txt", quotedQ, true).matched);
}

TEST_CASE("FuzzyMatcher highlight spans coalescing and UTF-16 alignment") {
    // Consecutive fuzzy matches coalesce into minimal spans
    QueryTerm fz = makeTerm("se");
    auto res = matchName("search_engine.cpp", "Search_Engine.cpp", fz, true);
    ASSERT_TRUE(res.matched);
    ASSERT_EQ(res.spans.size(), size_t{1});
    EXPECT_EQ(res.spans[0].start, uint16_t{0});
    EXPECT_EQ(res.spans[0].len, uint16_t{2});

    // Non-consecutive fuzzy match produces separate spans, coalesced per run
    QueryTerm fz2 = makeTerm("seng");
    auto res2 = matchName("search_engine.cpp", "Search_Engine.cpp", fz2, true);
    ASSERT_TRUE(res2.matched);
    ASSERT_EQ(res2.spans.size(), size_t{2});
    EXPECT_EQ(res2.spans[0].start, uint16_t{0});
    EXPECT_EQ(res2.spans[0].len, uint16_t{1});
    EXPECT_EQ(res2.spans[1].start, uint16_t{7});
    EXPECT_EQ(res2.spans[1].len, uint16_t{3});

    // UTF-16 offset accuracy for multi-byte UTF-8 ("café_report.txt": 'é' is 2 bytes UTF-8, 1 unit UTF-16)
    QueryTerm rep = makeTerm("report");
    auto uniRes = matchName("caf\xC3\xA9_report.txt", "Caf\xC3\xA9_Report.txt", rep, true);
    ASSERT_TRUE(uniRes.matched);
    ASSERT_EQ(uniRes.spans.size(), size_t{1});
    EXPECT_EQ(uniRes.spans[0].start, uint16_t{5});
    EXPECT_EQ(uniRes.spans[0].len, uint16_t{6});

    // Surrogate pair emoji ("🚀launch.exe": 🚀 is 4 bytes UTF-8, 2 units UTF-16)
    QueryTerm launch = makeTerm("launch");
    auto emojiRes = matchName("\xF0\x9F\x9A\x80launch.exe", "\xF0\x9F\x9A\x80Launch.exe", launch, true);
    ASSERT_TRUE(emojiRes.matched);
    ASSERT_EQ(emojiRes.spans.size(), size_t{1});
    EXPECT_EQ(emojiRes.spans[0].start, uint16_t{2});
    EXPECT_EQ(emojiRes.spans[0].len, uint16_t{6});
}

TEST_CASE("FuzzyMatcher compound words and false-positive rejection (formdata vs information_database)") {
    QueryTerm formdata = makeTerm("formdata");

    // True matches: exact, separator-agnostic prefix, separator-agnostic word-boundary
    auto exactStem = matchName("formdata.dat", "FormData.dat", formdata, true);
    auto sepExact = matchName("form data.dat", "Form Data.dat", formdata, true);
    auto sepPrefix = matchName("form data (2024).dat", "Form Data (2024).dat", formdata, true);
    auto sepDot = matchName("form.data.2024.1080p.mp4", "Form.Data.2024.1080p.mp4", formdata, true);
    auto sepBoundary = matchName("studio - form data.dat", "Studio - Form Data.dat", formdata, true);

    ASSERT_TRUE(exactStem.matched);
    ASSERT_TRUE(sepExact.matched);
    ASSERT_TRUE(sepPrefix.matched);
    ASSERT_TRUE(sepDot.matched);
    ASSERT_TRUE(sepBoundary.matched);

    EXPECT_GT(exactStem.score, sepExact.score);
    EXPECT_GT(sepExact.score, sepPrefix.score);
    EXPECT_GE(sepPrefix.score, 550);
    EXPECT_GE(sepDot.score, 550);
    EXPECT_GE(sepBoundary.score, 370);
    EXPECT_GT(sepPrefix.score, sepBoundary.score);

    // Highlight spans for "Form Data (2024).dat" should highlight "Form" [0,4] and "Data" [5,4]
    ASSERT_EQ(sepPrefix.spans.size(), size_t{2});
    EXPECT_EQ(sepPrefix.spans[0].start, uint16_t{0});
    EXPECT_EQ(sepPrefix.spans[0].len, uint16_t{4});
    EXPECT_EQ(sepPrefix.spans[1].start, uint16_t{5});
    EXPECT_EQ(sepPrefix.spans[1].len, uint16_t{4});

    // False positives that MUST be rejected
    EXPECT_FALSE(matchName("information_database", "information_database", formdata, true).matched);
    EXPECT_FALSE(matchName("performance_dataset", "performance_dataset", formdata, true).matched);
    EXPECT_FALSE(matchName("information_database.json", "information_database.json", formdata, true).matched);
    EXPECT_FALSE(matchName("performance_dataset.json", "performance_dataset.json", formdata, true).matched);
    EXPECT_FALSE(matchName("transformation_manager.dll", "Transformation_Manager.dll", formdata, true).matched);
    EXPECT_FALSE(matchName("internationalization_manager.js", "internationalization_manager.js", formdata, true).matched);
    EXPECT_FALSE(matchName("configuration_manifest.xml", "configuration_manifest.xml", formdata, true).matched);

    // Legitimate typo queries still work at word boundaries
    QueryTerm fromdata = makeTerm("fromdata");
    EXPECT_TRUE(matchName("formdata.dat", "FormData.dat", fromdata, true).matched);
    EXPECT_FALSE(matchName("information_database.json", "information_database.json", fromdata, true).matched);

    QueryTerm formdta = makeTerm("formdta");
    EXPECT_TRUE(matchName("formdata.dat", "FormData.dat", formdta, true).matched);
    EXPECT_TRUE(matchName("form data (2024).dat", "Form Data (2024).dat", formdta, true).matched);
    EXPECT_FALSE(matchName("information_database.json", "information_database.json", formdta, true).matched);
}

TEST_CASE("FuzzyMatcher rejects cross-word noise and handles season boundaries") {
    // Reject cross-word fuzzy noise on long multi-token filenames
    QueryTerm loki = makeTerm("loki");
    EXPECT_FALSE(matchName("[archive].the.local.kit.2019.final.720p.x264.mp4",
                           "[Archive].The.Local.Kit.2019.Final.720p.x264.mp4", loki, true).matched);
    EXPECT_FALSE(matchName("catalog and the long kit (2023)",
                           "Catalog And The Long Kit (2023)", loki, true).matched);

    QueryTerm thor = makeTerm("thor");
    EXPECT_FALSE(matchName("guide.to.threshold.s08e01.draft.web.h264.record.mkv",
                           "Guide.to.Threshold.S08E01.Draft.WEB.H264.Record.mkv", thor, true).matched);
    EXPECT_FALSE(matchName("[studio].project.alpha.and.the.history.of.the.ten.rules.2021.1080p.draft.mp4",
                           "[Studio].Project.Alpha.and.the.History.of.the.Ten.Rules.2021.1080p.Draft.mp4", thor, true).matched);
    EXPECT_FALSE(matchName("pkgverify... (tor).txt",
                           "PkgVerify... (TOR).txt", thor, true).matched);

    QueryTerm bear = makeTerm("bear");
    EXPECT_FALSE(matchName("why module_s new engine is breaking rules_(360p).mp4",
                           "Why Module_s NEW Engine is Breaking Rules_(360P).mp4", bear, true).matched);
    EXPECT_FALSE(matchName("doc.benchmark.2020.1080p.release.archive.mp4",
                           "Doc.Benchmark.2020.1080p.Release.Archive.mp4", bear, true).matched);

    QueryTerm suits = makeTerm("suits");
    EXPECT_FALSE(matchName("summary.audit ts.srt",
                           "Summary.Audit Ts.srt", suits, true).matched);

    QueryTerm silo = makeTerm("silo");
    EXPECT_FALSE(matchName("sloven\xC4\x8Dina.slo.srt",
                           "Sloven\xC4\x8Dina.slo.srt", silo, true).matched);

    QueryTerm demo = makeTerm("demo");
    auto demoHit = matchName("demos01e2_2.mp4", "DemoS01E2_2.mp4", demo, true);
    ASSERT_TRUE(demoHit.matched);
    EXPECT_GE(demoHit.score, 630);

    // Compound match must end on a word/number/season boundary ("formdata" must not match "form_datagrid")
    QueryTerm formdata = makeTerm("formdata");
    EXPECT_FALSE(matchName("form_datagrid.exe", "form_datagrid.exe", formdata, true).matched);
}

TEST_CASE("FuzzyMatcher direct/fuzzy score helpers match matchName exactly") {
    struct Case {
        const char* query;
        const char* lowerName;
        const char* origName;
        bool isQuoted = false;
    };

    const Case cases[] = {
        { "search", "search", "Search" },
        { "search", "search.cpp", "Search.cpp" },
        { "search", "search_engine.cpp", "Search_Engine.cpp" },
        { "search", "searching.cpp", "Searching.cpp" },
        { "search", "my_search_tool.cpp", "my_search_tool.cpp" },
        { "search", "mysearchengine.cpp", "mySearchEngine.cpp" },
        { "search", "research.cpp", "research.cpp" },
        { "*search*", "mysearch.cpp", "mysearch.cpp" },
        { "formdata", "form data (2024).dat", "Form Data (2024).dat" },
        { "formdata", "studio - form data.dat", "Studio - Form Data.dat" },
        { "seng", "search_engine.cpp", "Search_Engine.cpp" },
        { "search", "s_e_a_r_c_h.txt", "s_e_a_r_c_h.txt" },
        { "serach", "search_engine.cpp", "Search_Engine.cpp" },
        { "cinfig", "config.json", "config.json" },
        { "searrch", "search.txt", "search.txt" },
        { "fromdata", "form.data.1.2024.mp4", "Form.Data.1.2024.mp4" },
        { "formdata", "information_database.json", "information_database.json" },
        { "loki", "catalog and the long kit (2023)", "Catalog And The Long Kit (2023)" },
        { "thor", "guide.to.threshold.s08e01.mkv", "Guide.to.Threshold.S08E01.mkv" },
        { "bear", "doc.benchmark.2020.mp4", "Doc.Benchmark.2020.mp4" },
        { "srch", "search.txt", "search.txt", true },
    };

    FuzzyScratch scratch;
    for (const auto& c : cases) {
        QueryTerm term = makeTerm(c.query, c.isQuoted);
        PreparedTerm pt = prepareTerm(term);

        const MatchResult resDirect = matchName(c.lowerName, c.origName, term, false);
        const int directScore = matchNameDirectScore(c.lowerName, c.origName, pt);
        EXPECT_EQ(directScore > 0, resDirect.matched);
        if (resDirect.matched) {
            EXPECT_EQ(directScore, resDirect.score);
        }

        const MatchResult resFuzzy = matchName(c.lowerName, c.origName, term, true);
        if (directScore == 0) {
            const int fuzzyScore = matchNameFuzzyScore(c.lowerName, c.origName, pt, scratch);
            EXPECT_EQ(fuzzyScore > 0, resFuzzy.matched);
            if (resFuzzy.matched) {
                EXPECT_EQ(fuzzyScore, resFuzzy.score);
            }
        }
    }
}

TEST_CASE("FuzzyMatcher adversarial wildcard patterns and span extraction") {
    // Worst-case multi-star mismatch pattern must finish quickly without exponential backtracking
    const std::string longA(240, 'a');
    const QueryTerm advMismatch =
        makeTerm("*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*z");

    const auto t0 = std::chrono::steady_clock::now();
    const MatchResult misRes = matchName(longA, longA, advMismatch, true);
    const auto elapsedMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_FALSE(misRes.matched);
    EXPECT_LT(elapsedMs, 50.0);

    // Multi-star match with long repeating prefix
    const std::string longAB = std::string(180, 'a') + "b" + std::string(20, 'a') + "z";
    const QueryTerm advMatch = makeTerm("*a*a*a*a*a*a*a*a*a*a*a*a*b*z");
    const auto t1 = std::chrono::steady_clock::now();
    const MatchResult okRes = matchName(longAB, longAB, advMatch, true);
    const auto elapsedMatchMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    ASSERT_TRUE(okRes.matched);
    EXPECT_EQ(okRes.score, 300);
    EXPECT_FALSE(okRes.spans.empty());
    EXPECT_LT(elapsedMatchMs, 50.0);

    // Exact span alignment with UTF-8 + '?' + '*'
    const QueryTerm utfTerm = makeTerm("caf?*rep*.txt");
    const MatchResult utfRes =
        matchName("caf\xC3\xA9_report.txt", "Caf\xC3\xA9_Report.txt", utfTerm, true);
    ASSERT_TRUE(utfRes.matched);
    ASSERT_EQ(utfRes.spans.size(), size_t{3});
    EXPECT_EQ(utfRes.spans[0].start, uint16_t{0});
    EXPECT_EQ(utfRes.spans[0].len, uint16_t{4});
    EXPECT_EQ(utfRes.spans[1].start, uint16_t{5});
    EXPECT_EQ(utfRes.spans[1].len, uint16_t{3});
    EXPECT_EQ(utfRes.spans[2].start, uint16_t{11});
    EXPECT_EQ(utfRes.spans[2].len, uint16_t{4});

    // Unstarred trailing segment must anchor to end of string
    EXPECT_FALSE(matchName("aaaaaaaaaa_b_cccc", "aaaaaaaaaa_b_cccc",
                           makeTerm("*a*a*a*a*b"), true).matched);
    const MatchResult anchoredEnd = matchName("aaaaaaaaaa_b_aaaab", "aaaaaaaaaa_b_aaaab",
                                              makeTerm("*a*a*a*a*b"), true);
    ASSERT_TRUE(anchoredEnd.matched);
    ASSERT_FALSE(anchoredEnd.spans.empty());
    const auto& lastSpan = anchoredEnd.spans.back();
    EXPECT_EQ(static_cast<size_t>(lastSpan.start) + lastSpan.len, size_t{18});
}

TEST_MAIN()
