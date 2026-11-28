#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace searcher {

class Json {
public:
    enum class Type {
        Null,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object
    };

    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;

    Json() = default;
    Json(std::nullptr_t) : value_(std::monostate{}) {}
    Json(bool v) : value_(v) {}
    Json(int v) : value_(static_cast<int64_t>(v)) {}
    Json(uint32_t v) : value_(static_cast<int64_t>(v)) {}
    Json(long v) : value_(static_cast<int64_t>(v)) {}
    Json(unsigned long v) : value_(static_cast<int64_t>(v)) {}
    Json(int64_t v) : value_(v) {}
    Json(uint64_t v);
    Json(double v) : value_(v) {}
    Json(const char* v);
    Json(std::string v) : value_(std::move(v)) {}
    Json(std::string_view v) : value_(std::string(v)) {}
    Json(Array v) : value_(std::move(v)) {}
    Json(Object v) : value_(std::move(v)) {}

    static Json object() { return Json(Object{}); }
    static Json array() { return Json(Array{}); }

    Type type() const;

    bool isNull() const { return std::holds_alternative<std::monostate>(value_); }
    bool isBool() const { return std::holds_alternative<bool>(value_); }
    bool isInt() const { return std::holds_alternative<int64_t>(value_); }
    bool isDouble() const { return std::holds_alternative<double>(value_); }
    bool isNumber() const { return isInt() || isDouble(); }
    bool isString() const { return std::holds_alternative<std::string>(value_); }
    bool isArray() const { return std::holds_alternative<Array>(value_); }
    bool isObject() const { return std::holds_alternative<Object>(value_); }

    bool asBool(bool fallback = false) const;
    int64_t asInt(int64_t fallback = 0) const;
    double asDouble(double fallback = 0.0) const;
    const std::string& asString() const;
    const Array& asArray() const;
    Array& asArrayMut();
    const Object& asObject() const;
    Object& asObjectMut();

    bool contains(std::string_view key) const;

    // Safe const lookup: returns static null Json if missing or wrong type.
    const Json& at(std::string_view key) const;
    const Json& at(size_t index) const;

    const Json& operator[](std::string_view key) const;
    Json& operator[](std::string_view key);

    void push_back(Json val);
    size_t size() const;
    bool empty() const;

    std::string dump(int indent = -1) const;
    static std::optional<Json> parse(std::string_view input, std::string* errOut = nullptr);

    bool operator==(const Json& other) const = default;

private:
    using Variant = std::variant<std::monostate, bool, int64_t, double, std::string, Array, Object>;
    Variant value_;

    void dumpImpl(std::string& out, int indent, int depth) const;
};

} // namespace searcher
