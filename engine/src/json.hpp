#pragma once
// Minimal JSON value, parser and serializer for the bridge protocol.
// The wire schema is fixed and known (reports, headers, status, control);
// this covers exactly JSON (objects, arrays, strings, numbers, bool, null)
// with strict-enough parsing: trailing garbage is rejected.
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lucid {

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;  // insertion order preserved

    static Json null() { return Json{}; }
    static Json makeBool(bool b) { Json j; j.type = Type::Bool; j.boolean = b; return j; }
    static Json makeNumber(double n) { Json j; j.type = Type::Number; j.number = n; return j; }
    static Json makeString(std::string s) { Json j; j.type = Type::String; j.str = std::move(s); return j; }
    static Json makeArray() { Json j; j.type = Type::Array; return j; }
    static Json makeObject() { Json j; j.type = Type::Object; return j; }

    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }
    bool isNumber() const { return type == Type::Number; }
    bool isBool() const { return type == Type::Bool; }

    const Json *find(const std::string &key) const {
        if (type != Type::Object) return nullptr;
        for (const auto &[k, v] : obj) if (k == key) return &v;
        return nullptr;
    }
    Json *find(const std::string &key) {
        if (type != Type::Object) return nullptr;
        for (auto &[k, v] : obj) if (k == key) return &v;
        return nullptr;
    }
    void set(const std::string &key, Json value) {
        if (type != Type::Object) { type = Type::Object; obj.clear(); }
        for (auto &[k, v] : obj) if (k == key) { v = std::move(value); return; }
        obj.emplace_back(key, std::move(value));
    }

    std::optional<std::string> asString() const {
        if (type != Type::String) return std::nullopt;
        return str;
    }
    std::optional<double> asNumber() const {
        if (type != Type::Number) return std::nullopt;
        return number;
    }
    std::optional<bool> asBool() const {
        if (type != Type::Bool) return std::nullopt;
        return boolean;
    }
    std::optional<int64_t> asInt() const {
        if (type != Type::Number) return std::nullopt;
        return static_cast<int64_t>(number);
    }
};

std::optional<Json> parseJson(const std::string &text);
std::string stringifyJson(const Json &j);

}  // namespace lucid
