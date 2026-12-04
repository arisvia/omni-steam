#include "omni_check.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "OmniPlatform/JsonField.h"

namespace Json = OmniPlatform::JsonField;

namespace {

void TestDepthScoping() {
    // A nested object's keys must never shadow the outer document (the bug the
    // old regex extractors had: "name" inside associations won over common.name).
    const std::string doc = R"({"common":{"associations":{"0":{"name":"miHoYo"}},"name":"Real Name"},"name":"outer"})";
    OMNI_CHECK(Json::GetString(doc, "name") == "outer");
    const std::string common = Json::ObjectText(doc, "common");
    OMNI_CHECK(Json::GetString(common, "name") == "Real Name");
    OMNI_CHECK(Json::GetString(doc, "missing").empty());
    OMNI_CHECK(Json::ObjectText(doc, "missing").empty());
    std::cout << "[PASS] TestDepthScoping\n";
}

void TestEscapesAndQuotes() {
    // Braces/quotes inside string values must not confuse container balancing.
    const std::string doc = R"({"a":"brace { and } quote \" inside","b":{"x":1},"c":"tail"})";
    OMNI_CHECK(Json::GetString(doc, "a") == R"(brace { and } quote \" inside)");
    OMNI_CHECK(Json::ObjectText(doc, "b") == R"({"x":1})");
    OMNI_CHECK(Json::GetString(doc, "c") == "tail");
    // Escaped backslash before the closing quote: the string ends at the right quote.
    const std::string trailing = R"({"path":"C:\\Games\\"})";
    OMNI_CHECK(Json::GetString(trailing, "path") == R"(C:\\Games\\)");
    std::cout << "[PASS] TestEscapesAndQuotes\n";
}

void TestScalarsAndMaps() {
    const std::string doc =
        R"({"active":true,"pid":4242,"negative":-5,"fraction":1.5,"hooks":{"A":true,"B":false,"C":"notbool"},"layout":{"n":7,"m":"skip"},"anchors":{"X":"0x1234","Y":9}})";
    OMNI_CHECK(Json::GetBool(doc, "active"));
    OMNI_CHECK(!Json::GetBool(doc, "missing"));
    OMNI_CHECK(Json::GetUint(doc, "pid") == 4242);
    OMNI_CHECK(Json::GetUint(doc, "negative") == 0); // digits-only contract
    OMNI_CHECK(Json::GetUint(doc, "fraction") == 1); // leading digits, like the old regex
    const auto bools = Json::GetBoolMap(doc, "hooks");
    OMNI_CHECK(bools.size() == 2);
    OMNI_CHECK(bools[0].first == "A" && bools[0].second);
    OMNI_CHECK(bools[1].first == "B" && !bools[1].second);
    const auto nums = Json::GetUintMap(doc, "layout");
    OMNI_CHECK(nums.size() == 1 && nums[0].first == "n" && nums[0].second == 7);
    const auto strs = Json::GetStringMap(doc, "anchors");
    OMNI_CHECK(strs.size() == 1 && strs[0].first == "X" && strs[0].second == "0x1234");
    std::cout << "[PASS] TestScalarsAndMaps\n";
}

void TestMalformedAndContainerEnd() {
    OMNI_CHECK(Json::GetString("", "k").empty());
    OMNI_CHECK(Json::GetString("{", "k").empty());
    OMNI_CHECK(Json::GetString(R"({"k":"unterminated)", "k").empty());
    OMNI_CHECK(Json::ObjectText(R"({"k":{"x":1)", "k").empty());                      // unbalanced
    OMNI_CHECK(Json::GetUint(R"({"k":99999999999999999999999})", "k") == UINT64_MAX); // saturates
    // FindContainerEnd handles arrays and mixed nesting.
    const std::string arr = R"({"list":[1,{"a":2},[3]],"after":1})";
    const size_t open = arr.find('[');
    const size_t close = Json::FindContainerEnd(arr, open);
    OMNI_CHECK(close != std::string::npos && arr[close] == ']');
    OMNI_CHECK(Json::FindContainerEnd(arr, 0) == arr.size() - 1);
    OMNI_CHECK(Json::FindContainerEnd("no container", 0) == std::string::npos);
    std::cout << "[PASS] TestMalformedAndContainerEnd\n";
}

void TestObjectMembersIteration() {
    // Document order preserved; nested containers skipped wholesale; values raw.
    const std::string body = R"("first":{"deep":{"x":1}},"second":"s","third":3,"arr":[1,2])";
    Json::ObjectMembers members(body);
    std::string_view key, value;
    OMNI_CHECK(members.Next(key, value) && key == "first" && value == R"({"deep":{"x":1}})");
    OMNI_CHECK(members.Next(key, value) && key == "second" && value == R"("s")");
    OMNI_CHECK(members.Next(key, value) && key == "third" && value == "3");
    OMNI_CHECK(members.Next(key, value) && key == "arr" && value == "[1,2]");
    OMNI_CHECK(!members.Next(key, value));
    std::cout << "[PASS] TestObjectMembersIteration\n";
}

} // namespace

int main() {
    std::cout << "Running OmniSteam JsonField Tests...\n";
    TestDepthScoping();
    TestEscapesAndQuotes();
    TestScalarsAndMaps();
    TestMalformedAndContainerEnd();
    TestObjectMembersIteration();
    std::cout << "All JsonField Tests Passed!\n";
    return 0;
}