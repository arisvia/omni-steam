#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Minimal quote/escape-aware JSON field extraction shared by the manager's
// consumers (store search, public PICS, core_status.json, GitHub releases).
// This is deliberately NOT a full parser: values are returned as raw JSON
// text (escapes intact) and lookups are depth-scoped so a nested object's
// keys never shadow the outer document. Callers that need decoded strings
// unescape themselves.
namespace OmniPlatform {
namespace JsonField {

// Depth-1 string value for "key", raw (escapes preserved). "" when absent.
std::string GetString(std::string_view json, std::string_view key);

// Position of the quote/escape-aware matching closer for the '{' or '[' at
// `open` (npos when missing/unbalanced). Exposed for scanners that walk
// heterogeneous documents (e.g. store search items) themselves.
size_t FindContainerEnd(std::string_view json, size_t open);

// Depth-1 object value for "key", including the outer braces. "" when absent.
// (Named ObjectText, not GetObject: windows.h #defines GetObject.)
std::string ObjectText(std::string_view json, std::string_view key);

// Depth-1 unsigned integer value for "key". 0 when absent or malformed.
uint64_t GetUint(std::string_view json, std::string_view key);

// Depth-1 boolean value for "key". false when absent.
bool GetBool(std::string_view json, std::string_view key);

// Flat depth-1 key/value maps of a named object, in document order.
// String values keep their raw escapes; Uint entries skip non-numeric values.
std::vector<std::pair<std::string, std::string>> GetStringMap(std::string_view json, std::string_view objectKey);
std::vector<std::pair<std::string, bool>> GetBoolMap(std::string_view json, std::string_view objectKey);
std::vector<std::pair<std::string, uint64_t>> GetUintMap(std::string_view json, std::string_view objectKey);

// Depth-1 member cursor over an object body (text between braces, or a whole
// document). Nested containers are skipped wholesale. Values are raw JSON
// text: strings keep their quotes, objects keep their braces.
class ObjectMembers {
public:
    explicit ObjectMembers(std::string_view body);
    bool Next(std::string_view& key, std::string_view& value);

private:
    size_t SkipValueEnd(size_t valueStart) const;

    std::string_view body_;
    size_t pos_ = 0;
};

} // namespace JsonField
} // namespace OmniPlatform