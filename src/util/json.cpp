#include "util/json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace searcher {

namespace {

const Json& nullJson() {
    static const Json kNull;
    return kNull;
}

void appendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void escapeJsonString(std::string_view s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20u) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned int>(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : s_(input) {
        // Skip optional UTF-8 BOM
        if (s_.size() >= 3 &&
            static_cast<unsigned char>(s_[0]) == 0xEF &&
            static_cast<unsigned char>(s_[1]) == 0xBB &&
            static_cast<unsigned char>(s_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    std::optional<Json> parseRoot(std::string* errOut) {
        skipWhitespace();
        if (pos_ >= s_.size()) {
            return fail("Empty JSON input", errOut);
        }
        auto val = parseValue(0, errOut);
        if (!val.has_value()) {
            return std::nullopt;
        }
        skipWhitespace();
        if (pos_ != s_.size()) {
            return fail("Unexpected trailing characters after JSON value", errOut);
        }
        return val;
    }

private:
    static constexpr int kMaxDepth = 512;
    std::string_view s_;
    size_t pos_ = 0;

    std::nullopt_t fail(const char* msg, std::string* errOut) const {
        if (errOut) {
            size_t line = 1;
            size_t col = 1;
            for (size_t i = 0; i < pos_ && i < s_.size(); ++i) {
                if (s_[i] == '\n') {
                    ++line;
                    col = 1;
                } else {
                    ++col;
                }
            }
            *errOut = std::string(msg) + " at line " + std::to_string(line) +
                      ", column " + std::to_string(col);
        }
        return std::nullopt;
    }

    void skipWhitespace() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    std::optional<Json> parseValue(int depth, std::string* errOut) {
        if (depth > kMaxDepth) {
            return fail("Maximum JSON nesting depth exceeded", errOut);
        }
        skipWhitespace();
        if (pos_ >= s_.size()) {
            return fail("Unexpected end of JSON input", errOut);
        }
        const char c = s_[pos_];
        switch (c) {
        case 'n': return parseLiteral("null", Json(nullptr), errOut);
        case 't': return parseLiteral("true", Json(true), errOut);
        case 'f': return parseLiteral("false", Json(false), errOut);
        case '"': {
            auto str = parseString(errOut);
            if (!str.has_value()) return std::nullopt;
            return Json(std::move(*str));
        }
        case '[': return parseArray(depth, errOut);
        case '{': return parseObject(depth, errOut);
        default:
            if (c == '-' || (c >= '0' && c <= '9')) {
                return parseNumber(errOut);
            }
            return fail("Unexpected character while parsing JSON value", errOut);
        }
    }

    std::optional<Json> parseLiteral(std::string_view lit, Json result, std::string* errOut) {
        if (s_.substr(pos_, lit.size()) != lit) {
            return fail("Invalid literal in JSON", errOut);
        }
        pos_ += lit.size();
        return result;
    }

    bool parseHex4(uint32_t& outVal) {
        if (pos_ + 4 > s_.size()) {
            return false;
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_ + i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + (c - 'A'));
            else return false;
        }
        pos_ += 4;
        outVal = v;
        return true;
    }

    std::optional<std::string> parseString(std::string* errOut) {
        if (pos_ >= s_.size() || s_[pos_] != '"') {
            return fail("Expected '\"'", errOut);
        }
        ++pos_;
        std::string out;
        while (pos_ < s_.size()) {
            const unsigned char ch = static_cast<unsigned char>(s_[pos_]);
            if (ch == '"') {
                ++pos_;
                return out;
            }
            if (ch < 0x20u) {
                return fail("Unescaped control character in JSON string", errOut);
            }
            if (ch != '\\') {
                out.push_back(static_cast<char>(ch));
                ++pos_;
                continue;
            }
            ++pos_;
            if (pos_ >= s_.size()) {
                return fail("Unterminated escape sequence in JSON string", errOut);
            }
            const char esc = s_[pos_++];
            switch (esc) {
            case '"':  out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/'); break;
            case 'b':  out.push_back('\b'); break;
            case 'f':  out.push_back('\f'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parseHex4(cp)) {
                    return fail("Invalid \\uXXXX escape in JSON string", errOut);
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (pos_ + 2 > s_.size() || s_[pos_] != '\\' || s_[pos_ + 1] != 'u') {
                        return fail("Missing low surrogate in JSON string", errOut);
                    }
                    pos_ += 2;
                    uint32_t low = 0;
                    if (!parseHex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                        return fail("Invalid low surrogate in JSON string", errOut);
                    }
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    return fail("Unexpected lone low surrogate in JSON string", errOut);
                }
                appendUtf8Codepoint(out, cp);
                break;
            }
            default:
                return fail("Invalid escape character in JSON string", errOut);
            }
        }
        return fail("Unterminated JSON string", errOut);
    }

    std::optional<Json> parseNumber(std::string* errOut) {
        const size_t start = pos_;
        if (s_[pos_] == '-') {
            ++pos_;
            if (pos_ >= s_.size()) {
                return fail("Invalid number in JSON", errOut);
            }
        }

        if (s_[pos_] == '0') {
            ++pos_;
            if (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                return fail("Leading zeros not allowed in JSON number", errOut);
            }
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return fail("Invalid number in JSON", errOut);
        }

        bool isFloat = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return fail("Expected digit after decimal point in JSON number", errOut);
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                ++pos_;
            }
        }

        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                return fail("Expected digit in exponent of JSON number", errOut);
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                ++pos_;
            }
        }

        const std::string_view numSlice = s_.substr(start, pos_ - start);
        if (!isFloat) {
            int64_t ival = 0;
            const auto res = std::from_chars(numSlice.data(), numSlice.data() + numSlice.size(), ival);
            if (res.ec == std::errc{} && res.ptr == numSlice.data() + numSlice.size()) {
                return Json(ival);
            }
        }

        double dval = 0.0;
        const auto res = std::from_chars(numSlice.data(), numSlice.data() + numSlice.size(), dval);
        if (res.ec != std::errc{} || res.ptr != numSlice.data() + numSlice.size() || !std::isfinite(dval)) {
            return fail("Number out of range in JSON", errOut);
        }
        return Json(dval);
    }

    std::optional<Json> parseArray(int depth, std::string* errOut) {
        ++pos_; // '['
        Json::Array arr;
        skipWhitespace();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return Json(std::move(arr));
        }

        while (true) {
            auto elem = parseValue(depth + 1, errOut);
            if (!elem.has_value()) {
                return std::nullopt;
            }
            arr.push_back(std::move(*elem));
            skipWhitespace();
            if (pos_ >= s_.size()) {
                return fail("Unterminated JSON array", errOut);
            }
            if (s_[pos_] == ']') {
                ++pos_;
                return Json(std::move(arr));
            }
            if (s_[pos_] != ',') {
                return fail("Expected ',' or ']' in JSON array", errOut);
            }
            ++pos_;
        }
    }

    std::optional<Json> parseObject(int depth, std::string* errOut) {
        ++pos_; // '{'
        Json::Object obj;
        skipWhitespace();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return Json(std::move(obj));
        }

        while (true) {
            skipWhitespace();
            if (pos_ >= s_.size() || s_[pos_] != '"') {
                return fail("Expected string key in JSON object", errOut);
            }
            auto key = parseString(errOut);
            if (!key.has_value()) {
                return std::nullopt;
            }
            skipWhitespace();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                return fail("Expected ':' after key in JSON object", errOut);
            }
            ++pos_;
            auto val = parseValue(depth + 1, errOut);
            if (!val.has_value()) {
                return std::nullopt;
            }
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skipWhitespace();
            if (pos_ >= s_.size()) {
                return fail("Unterminated JSON object", errOut);
            }
            if (s_[pos_] == '}') {
                ++pos_;
                return Json(std::move(obj));
            }
            if (s_[pos_] != ',') {
                return fail("Expected ',' or '}' in JSON object", errOut);
            }
            ++pos_;
        }
    }
};

} // namespace

Json::Json(uint64_t v) {
    if (v <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        value_ = static_cast<int64_t>(v);
    } else {
        value_ = static_cast<double>(v);
    }
}

Json::Json(const char* v) {
    if (v == nullptr) {
        value_ = std::monostate{};
    } else {
        value_ = std::string(v);
    }
}

Json::Type Json::type() const {
    if (isNull()) return Type::Null;
    if (isBool()) return Type::Bool;
    if (isInt()) return Type::Int;
    if (isDouble()) return Type::Double;
    if (isString()) return Type::String;
    if (isArray()) return Type::Array;
    return Type::Object;
}

bool Json::asBool(bool fallback) const {
    if (const auto* b = std::get_if<bool>(&value_)) {
        return *b;
    }
    return fallback;
}

int64_t Json::asInt(int64_t fallback) const {
    if (const auto* i = std::get_if<int64_t>(&value_)) {
        return *i;
    }
    if (const auto* d = std::get_if<double>(&value_)) {
        if (std::isfinite(*d) &&
            *d >= -9223372036854775808.0 &&
            *d < 9223372036854775808.0) {
            return static_cast<int64_t>(*d);
        }
        return fallback;
    }
    return fallback;
}

double Json::asDouble(double fallback) const {
    if (const auto* d = std::get_if<double>(&value_)) {
        return *d;
    }
    if (const auto* i = std::get_if<int64_t>(&value_)) {
        return static_cast<double>(*i);
    }
    return fallback;
}

const std::string& Json::asString() const {
    static const std::string kEmpty;
    if (const auto* s = std::get_if<std::string>(&value_)) {
        return *s;
    }
    return kEmpty;
}

const Json::Array& Json::asArray() const {
    static const Array kEmpty;
    if (const auto* a = std::get_if<Array>(&value_)) {
        return *a;
    }
    return kEmpty;
}

Json::Array& Json::asArrayMut() {
    if (isNull()) {
        value_ = Array{};
    }
    auto* a = std::get_if<Array>(&value_);
    if (!a) {
        throw std::runtime_error("Json value is not an array");
    }
    return *a;
}

const Json::Object& Json::asObject() const {
    static const Object kEmpty;
    if (const auto* o = std::get_if<Object>(&value_)) {
        return *o;
    }
    return kEmpty;
}

Json::Object& Json::asObjectMut() {
    if (isNull()) {
        value_ = Object{};
    }
    auto* o = std::get_if<Object>(&value_);
    if (!o) {
        throw std::runtime_error("Json value is not an object");
    }
    return *o;
}

bool Json::contains(std::string_view key) const {
    const auto* o = std::get_if<Object>(&value_);
    if (!o) {
        return false;
    }
    return o->find(std::string(key)) != o->end();
}

const Json& Json::at(std::string_view key) const {
    const auto* o = std::get_if<Object>(&value_);
    if (!o) {
        return nullJson();
    }
    const auto it = o->find(std::string(key));
    if (it == o->end()) {
        return nullJson();
    }
    return it->second;
}

const Json& Json::at(size_t index) const {
    const auto* a = std::get_if<Array>(&value_);
    if (!a || index >= a->size()) {
        return nullJson();
    }
    return (*a)[index];
}

const Json& Json::operator[](std::string_view key) const {
    return at(key);
}

Json& Json::operator[](std::string_view key) {
    return asObjectMut()[std::string(key)];
}

void Json::push_back(Json val) {
    asArrayMut().push_back(std::move(val));
}

size_t Json::size() const {
    if (const auto* a = std::get_if<Array>(&value_)) {
        return a->size();
    }
    if (const auto* o = std::get_if<Object>(&value_)) {
        return o->size();
    }
    if (const auto* s = std::get_if<std::string>(&value_)) {
        return s->size();
    }
    return 0;
}

bool Json::empty() const {
    if (isNull()) return true;
    if (const auto* a = std::get_if<Array>(&value_)) return a->empty();
    if (const auto* o = std::get_if<Object>(&value_)) return o->empty();
    if (const auto* s = std::get_if<std::string>(&value_)) return s->empty();
    return false;
}

std::string Json::dump(int indent) const {
    std::string out;
    dumpImpl(out, indent, 0);
    return out;
}

void Json::dumpImpl(std::string& out, int indent, int depth) const {
    if (isNull()) {
        out += "null";
    } else if (const auto* b = std::get_if<bool>(&value_)) {
        out += (*b ? "true" : "false");
    } else if (const auto* i = std::get_if<int64_t>(&value_)) {
        char buf[32];
        const auto res = std::to_chars(buf, buf + sizeof(buf), *i);
        out.append(buf, res.ptr);
    } else if (const auto* d = std::get_if<double>(&value_)) {
        if (!std::isfinite(*d)) {
            out += "null";
        } else {
            char buf[64];
            const auto res = std::to_chars(buf, buf + sizeof(buf), *d);
            out.append(buf, res.ptr);
        }
    } else if (const auto* s = std::get_if<std::string>(&value_)) {
        escapeJsonString(*s, out);
    } else if (const auto* a = std::get_if<Array>(&value_)) {
        if (a->empty()) {
            out += "[]";
            return;
        }
        out.push_back('[');
        for (size_t idx = 0; idx < a->size(); ++idx) {
            if (idx > 0) out.push_back(',');
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>((depth + 1) * indent), ' ');
            }
            (*a)[idx].dumpImpl(out, indent, depth + 1);
        }
        if (indent >= 0) {
            out.push_back('\n');
            out.append(static_cast<size_t>(depth * indent), ' ');
        }
        out.push_back(']');
    } else if (const auto* o = std::get_if<Object>(&value_)) {
        if (o->empty()) {
            out += "{}";
            return;
        }
        out.push_back('{');
        bool first = true;
        for (const auto& [k, v] : *o) {
            if (!first) out.push_back(',');
            first = false;
            if (indent >= 0) {
                out.push_back('\n');
                out.append(static_cast<size_t>((depth + 1) * indent), ' ');
            }
            escapeJsonString(k, out);
            out.push_back(':');
            if (indent >= 0) {
                out.push_back(' ');
            }
            v.dumpImpl(out, indent, depth + 1);
        }
        if (indent >= 0) {
            out.push_back('\n');
            out.append(static_cast<size_t>(depth * indent), ' ');
        }
        out.push_back('}');
    }
}

std::optional<Json> Json::parse(std::string_view input, std::string* errOut) {
    JsonParser parser(input);
    return parser.parseRoot(errOut);
}

} // namespace searcher
