#include "OmniPlatform/JsonField.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace OmniPlatform {
namespace JsonField {

namespace {

bool IsJsonSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

size_t SkipSpace(std::string_view json, size_t pos) {
    while (pos < json.size() && IsJsonSpace(json[pos]))
        ++pos;
    return pos;
}

// Scans a quoted string starting at its opening quote; returns the position
// of the closing quote (npos when unterminated). Escape-aware.
size_t ScanStringEnd(std::string_view json, size_t openQuote) {
    bool escape = false;
    for (size_t i = openQuote + 1; i < json.size(); ++i) {
        const char c = json[i];
        if (escape)
            escape = false;
        else if (c == '\\')
            escape = true;
        else if (c == '"')
            return i;
    }
    return std::string_view::npos;
}

} // namespace

// Balances braces/brackets from an opening '{' or '['; returns the matching
// closer (npos when unbalanced). Quote/escape-aware so braces inside strings
// do not count.
size_t FindContainerEnd(std::string_view json, size_t open) {
    if (open >= json.size() || (json[open] != '{' && json[open] != '['))
        return std::string_view::npos;
    char stack[64];
    size_t depth = 0;
    for (size_t i = open; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"') {
            const size_t end = ScanStringEnd(json, i);
            if (end == std::string_view::npos)
                return std::string_view::npos;
            i = end;
            continue;
        }
        if (c == '{' || c == '[') {
            if (depth == sizeof(stack))
                return std::string_view::npos;
            stack[depth++] = c == '{' ? '}' : ']';
        } else if (c == '}' || c == ']') {
            if (depth == 0 || stack[depth - 1] != c)
                return std::string_view::npos;
            if (--depth == 0)
                return i;
        }
    }
    return std::string_view::npos;
}

// Iterates depth-1 members of an object body (the text between its braces,
// or a whole document). Nested containers are skipped wholesale, so a key
// inside a child object never matches at this level.
ObjectMembers::ObjectMembers(std::string_view body) : body_(body) {}

bool ObjectMembers::Next(std::string_view& key, std::string_view& value) {
    while (pos_ < body_.size()) {
        const size_t keyOpen = body_.find('"', pos_);
        if (keyOpen == std::string_view::npos)
            return false;
        const size_t keyClose = ScanStringEnd(body_, keyOpen);
        if (keyClose == std::string_view::npos)
            return false;
        pos_ = SkipSpace(body_, keyClose + 1);
        if (pos_ >= body_.size() || body_[pos_] != ':') {
            // Not a member (e.g. a string inside an array): resume after it.
            pos_ = keyClose + 1;
            continue;
        }
        const size_t valueStart = SkipSpace(body_, pos_ + 1);
        if (valueStart >= body_.size())
            return false;
        const size_t valueEnd = SkipValueEnd(valueStart);
        key = body_.substr(keyOpen + 1, keyClose - keyOpen - 1);
        value = body_.substr(valueStart, valueEnd - valueStart);
        pos_ = valueEnd;
        return true;
    }
    return false;
}

size_t ObjectMembers::SkipValueEnd(size_t valueStart) const {
    const char c = body_[valueStart];
    if (c == '"') {
        const size_t end = ScanStringEnd(body_, valueStart);
        return end == std::string_view::npos ? body_.size() : end + 1;
    }
    if (c == '{' || c == '[') {
        const size_t end = FindContainerEnd(body_, valueStart);
        return end == std::string_view::npos ? body_.size() : end + 1;
    }
    // Scalar literal: run to the next structural delimiter.
    size_t end = valueStart;
    while (end < body_.size() && body_[end] != ',' && body_[end] != '}' && body_[end] != ']' &&
           !IsJsonSpace(body_[end]))
        ++end;
    return end;
}

namespace {

// Finds the depth-1 raw value text for key. Accepts a whole document
// ("{...}") or a bare object body; both start scanning at depth 1.
std::string_view FindValue(std::string_view json, std::string_view key) {
    size_t start = SkipSpace(json, 0);
    if (start < json.size() && json[start] == '{')
        ++start;
    ObjectMembers members(json.substr(start));
    std::string_view memberKey, value;
    while (members.Next(memberKey, value)) {
        if (memberKey == key)
            return value;
    }
    return {};
}

uint64_t UintAt(std::string_view value) {
    uint64_t out = 0;
    for (char c : value) {
        if (c < '0' || c > '9')
            break;
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        // Saturate instead of overflowing on absurd values; callers treat
        // the result as an opaque counter/id.
        if (out > (UINT64_MAX - digit) / 10)
            return UINT64_MAX;
        out = out * 10 + digit;
    }
    return out;
}

template <typename T, typename Parse>
std::vector<std::pair<std::string, T>> CollectMap(std::string_view json, std::string_view objectKey, Parse parse) {
    std::vector<std::pair<std::string, T>> out;
    const std::string object = ObjectText(json, objectKey);
    if (object.empty())
        return out;
    ObjectMembers members(std::string_view(object).substr(1));
    std::string_view key, value;
    while (members.Next(key, value)) {
        std::optional<T> parsed = parse(value);
        if (parsed)
            out.emplace_back(std::string(key), *parsed);
    }
    return out;
}

} // namespace

std::string GetString(std::string_view json, std::string_view key) {
    const std::string_view value = FindValue(json, key);
    if (value.size() < 2 || value.front() != '"' || value.back() != '"')
        return "";
    return std::string(value.substr(1, value.size() - 2));
}

std::string ObjectText(std::string_view json, std::string_view key) {
    const std::string_view value = FindValue(json, key);
    if (value.empty() || value.front() != '{' || value.back() != '}')
        return "";
    return std::string(value);
}

uint64_t GetUint(std::string_view json, std::string_view key) {
    return UintAt(FindValue(json, key));
}

bool GetBool(std::string_view json, std::string_view key) {
    return FindValue(json, key) == "true";
}

std::vector<std::pair<std::string, std::string>> GetStringMap(std::string_view json, std::string_view objectKey) {
    return CollectMap<std::string>(json, objectKey, [](std::string_view value) -> std::optional<std::string> {
        if (value.size() < 2 || value.front() != '"' || value.back() != '"')
            return std::nullopt;
        return std::string(value.substr(1, value.size() - 2));
    });
}

std::vector<std::pair<std::string, bool>> GetBoolMap(std::string_view json, std::string_view objectKey) {
    return CollectMap<bool>(json, objectKey, [](std::string_view value) -> std::optional<bool> {
        if (value == "true")
            return true;
        if (value == "false")
            return false;
        return std::nullopt;
    });
}

std::vector<std::pair<std::string, uint64_t>> GetUintMap(std::string_view json, std::string_view objectKey) {
    return CollectMap<uint64_t>(json, objectKey, [](std::string_view value) -> std::optional<uint64_t> {
        if (value.empty() || value.front() < '0' || value.front() > '9')
            return std::nullopt;
        return UintAt(value);
    });
}

} // namespace JsonField
} // namespace OmniPlatform