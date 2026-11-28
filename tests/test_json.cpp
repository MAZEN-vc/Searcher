#include "test_runner.hpp"
#include "util/json.hpp"

#include <cstdint>
#include <string>

using namespace searcher;

TEST_CASE("Json primitives and accessors") {
    Json n;
    EXPECT_TRUE(n.isNull());
    EXPECT_TRUE(n.empty());

    Json b(true);
    EXPECT_TRUE(b.isBool());
    EXPECT_TRUE(b.asBool(false));
    EXPECT_EQ(b.asInt(99), int64_t{99});

    Json i(int64_t{-9876543210LL});
    EXPECT_TRUE(i.isInt());
    EXPECT_TRUE(i.isNumber());
    EXPECT_EQ(i.asInt(), int64_t{-9876543210LL});
    EXPECT_NEAR(i.asDouble(), -9876543210.0, 1.0);

    Json d(3.14159);
    EXPECT_TRUE(d.isDouble());
    EXPECT_TRUE(d.isNumber());
    EXPECT_NEAR(d.asDouble(), 3.14159, 1e-6);

    Json s("hello");
    EXPECT_TRUE(s.isString());
    EXPECT_EQ(s.asString(), "hello");
    EXPECT_EQ(s.size(), size_t{5});
}

TEST_CASE("Json escaping and round-trip dump") {
    Json obj = Json::object();
    obj["quote"] = "a\"b\\c";
    obj["controls"] = std::string("line1\nline2\r\t\b\f\x01");
    obj["empty"] = "";

    const std::string compact = obj.dump();
    std::string err;
    auto parsedCompact = Json::parse(compact, &err);
    ASSERT_TRUE(parsedCompact.has_value());
    EXPECT_EQ(*parsedCompact, obj);
    EXPECT_EQ((*parsedCompact)["quote"].asString(), "a\"b\\c");
    EXPECT_EQ((*parsedCompact)["controls"].asString(), std::string("line1\nline2\r\t\b\f\x01"));

    const std::string pretty = obj.dump(2);
    auto parsedPretty = Json::parse(pretty, &err);
    ASSERT_TRUE(parsedPretty.has_value());
    EXPECT_EQ(*parsedPretty, obj);
}

TEST_CASE("Json Unicode escapes, surrogate pairs, and UTF-8") {
    std::string err;
    auto parsed = Json::parse(
        R"({"bmp":"\u00E9\u65E5\u672C\u8A9E","emoji":"\uD83D\uDE80","raw":"café 🚀"})",
        &err);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ((*parsed)["bmp"].asString(), "\xC3\xA9\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E");
    EXPECT_EQ((*parsed)["emoji"].asString(), "\xF0\x9F\x9A\x80");
    EXPECT_EQ((*parsed)["raw"].asString(), "caf\xC3\xA9 \xF0\x9F\x9A\x80");

    // UTF-8 BOM prefix
    std::string withBom = "\xEF\xBB\xBF{\"ok\":true}";
    auto bomParsed = Json::parse(withBom, &err);
    ASSERT_TRUE(bomParsed.has_value());
    EXPECT_TRUE((*bomParsed)["ok"].asBool());
}

TEST_CASE("Json nested objects and arrays") {
    std::string err;
    auto root = Json::parse(R"({
        "name": "Searcher",
        "version": 2,
        "flags": [true, false, null, -5, 2.5],
        "nested": {
            "items": [
                {"id": 1, "tags": ["fast", "ntfs"]},
                {"id": 2, "tags": []}
            ]
        }
    })", &err);
    ASSERT_TRUE(root.has_value());
    EXPECT_TRUE(root->isObject());
    EXPECT_TRUE(root->contains("nested"));
    EXPECT_FALSE(root->contains("missing"));
    EXPECT_TRUE(root->at("missing").isNull());

    const Json& flags = root->at("flags");
    ASSERT_TRUE(flags.isArray());
    EXPECT_EQ(flags.size(), size_t{5});
    EXPECT_TRUE(flags.at(0).asBool());
    EXPECT_FALSE(flags.at(1).asBool(true));
    EXPECT_TRUE(flags.at(2).isNull());
    EXPECT_EQ(flags.at(3).asInt(), int64_t{-5});
    EXPECT_NEAR(flags.at(4).asDouble(), 2.5, 1e-9);
    EXPECT_TRUE(flags.at(99).isNull());

    const Json& items = root->at("nested").at("items");
    ASSERT_EQ(items.size(), size_t{2});
    EXPECT_EQ(items.at(0).at("id").asInt(), int64_t{1});
    EXPECT_EQ(items.at(0).at("tags").at(1).asString(), "ntfs");
    EXPECT_TRUE(items.at(1).at("tags").empty());

    // Round-trip nested structure
    auto reparsed = Json::parse(root->dump(4), &err);
    ASSERT_TRUE(reparsed.has_value());
    EXPECT_EQ(*reparsed, *root);
}

TEST_CASE("Json malformed input returns nullopt with error") {
    const char* badInputs[] = {
        "",
        "   \r\n\t ",
        "{",
        "[1, 2,]",
        R"({"a": 1,})",
        R"({"a": 1} trailing)",
        R"("unterminated)",
        R"("\q")",
        R"("\u123Z")",
        R"("\uD800")",
        R"({"a" 1})",
        "[1 2]",
        "01",
        "-",
        "1.",
        "tru",
        "nul"
    };

    for (const char* bad : badInputs) {
        std::string err;
        auto res = Json::parse(bad, &err);
        EXPECT_FALSE(res.has_value());
        EXPECT_FALSE(err.empty());
    }

    // Excessive depth
    std::string deep(600, '[');
    deep.append(600, ']');
    std::string err;
    auto deepRes = Json::parse(deep, &err);
    EXPECT_FALSE(deepRes.has_value());
    EXPECT_FALSE(err.empty());
}

TEST_MAIN()
