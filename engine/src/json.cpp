#include "json.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>

namespace lucid {
namespace {

struct Parser {
    const std::string &s;
    size_t i = 0;
    int depth = 0;
    explicit Parser(const std::string &text) : s(text) {}

    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i; }

    std::optional<Json> value() {
        if (++depth > 200) return std::nullopt;
        ws();
        std::optional<Json> r;
        if (i >= s.size()) r = std::nullopt;
        else if (s[i] == '{') r = object();
        else if (s[i] == '[') r = array();
        else if (s[i] == '"') { auto st = string(); if (st) r = Json::makeString(*st); }
        else if (s.compare(i, 4, "true") == 0) { i += 4; r = Json::makeBool(true); }
        else if (s.compare(i, 5, "false") == 0) { i += 5; r = Json::makeBool(false); }
        else if (s.compare(i, 4, "null") == 0) { i += 4; r = Json::null(); }
        else r = number();
        --depth;
        return r;
    }

    std::optional<Json> object() {
        Json j = Json::makeObject();
        ++i;  // {
        ws();
        if (i < s.size() && s[i] == '}') { ++i; return j; }
        while (true) {
            ws();
            auto key = string();
            if (!key) return std::nullopt;
            ws();
            if (i >= s.size() || s[i] != ':') return std::nullopt;
            ++i;
            auto v = value();
            if (!v) return std::nullopt;
            j.obj.emplace_back(*key, std::move(*v));
            ws();
            if (i >= s.size()) return std::nullopt;
            if (s[i] == ',') { ++i; continue; }
            if (s[i] == '}') { ++i; return j; }
            return std::nullopt;
        }
    }

    std::optional<Json> array() {
        Json j = Json::makeArray();
        ++i;  // [
        ws();
        if (i < s.size() && s[i] == ']') { ++i; return j; }
        while (true) {
            auto v = value();
            if (!v) return std::nullopt;
            j.arr.push_back(std::move(*v));
            ws();
            if (i >= s.size()) return std::nullopt;
            if (s[i] == ',') { ++i; continue; }
            if (s[i] == ']') { ++i; return j; }
            return std::nullopt;
        }
    }

    static void utf8Encode(std::string &out, uint32_t cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    std::optional<uint32_t> hex4() {
        if (i + 4 > s.size()) return std::nullopt;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else return std::nullopt;
        }
        return v;
    }

    std::optional<std::string> string() {
        if (i >= s.size() || s[i] != '"') return std::nullopt;
        ++i;
        std::string out;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return out;
            if (c == '\\') {
                if (i >= s.size()) return std::nullopt;
                char e = s[i++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        auto cp = hex4();
                        if (!cp) return std::nullopt;
                        uint32_t v = *cp;
                        if (v >= 0xD800 && v <= 0xDBFF) {
                            if (s.compare(i, 2, "\\u") != 0) return std::nullopt;
                            i += 2;
                            auto lo = hex4();
                            if (!lo || *lo < 0xDC00 || *lo > 0xDFFF) return std::nullopt;
                            v = 0x10000 + ((v - 0xD800) << 10) + (*lo - 0xDC00);
                        }
                        utf8Encode(out, v);
                        break;
                    }
                    default: return std::nullopt;
                }
            } else if (static_cast<unsigned char>(c) < 0x20) {
                return std::nullopt;
            } else {
                out += c;
            }
        }
        return std::nullopt;
    }

    std::optional<Json> number() {
        size_t start = i;
        if (i < s.size() && s[i] == '-') ++i;
        if (i >= s.size()) return std::nullopt;
        if (s[i] == '0') ++i;
        else {
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) return std::nullopt;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
        if (i < s.size() && s[i] == '.') {
            ++i;
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return std::nullopt;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            ++i;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return std::nullopt;
            while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
        }
        try {
            return Json::makeNumber(std::stod(s.substr(start, i - start)));
        } catch (...) {
            return std::nullopt;
        }
    }
};

void writeEscaped(const std::string &s, std::string &out) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

void writeValue(const Json &j, std::string &out) {
    switch (j.type) {
        case Json::Type::Null: out += "null"; break;
        case Json::Type::Bool: out += j.boolean ? "true" : "false"; break;
        case Json::Type::Number: {
            if (!std::isfinite(j.number)) { out += "null"; break; }
            char buf[40];
            double ip;
            if (std::modf(j.number, &ip) == 0.0 && std::abs(j.number) < 9.0e15) {
                std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(j.number));
            } else {
                std::snprintf(buf, sizeof(buf), "%.17g", j.number);
            }
            out += buf;
            break;
        }
        case Json::Type::String: writeEscaped(j.str, out); break;
        case Json::Type::Array: {
            out += '[';
            bool first = true;
            for (const auto &v : j.arr) { if (!first) out += ','; first = false; writeValue(v, out); }
            out += ']';
            break;
        }
        case Json::Type::Object: {
            out += '{';
            bool first = true;
            for (const auto &[k, v] : j.obj) {
                if (!first) out += ',';
                first = false;
                writeEscaped(k, out);
                out += ':';
                writeValue(v, out);
            }
            out += '}';
            break;
        }
    }
}

}  // namespace

std::optional<Json> parseJson(const std::string &text) {
    Parser p{text};
    auto v = p.value();
    if (!v) return std::nullopt;
    p.ws();
    if (p.i != text.size()) return std::nullopt;
    return v;
}

std::string stringifyJson(const Json &j) {
    std::string out;
    writeValue(j, out);
    return out;
}

}  // namespace lucid
