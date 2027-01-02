#include "tests/common.hpp"

#include "include/UTL/json.hpp"

// _______________________ INCLUDES _______________________

#include <cmath>  // nan()
#include <limits> // numeric_limits<>
#include <string> // string

// ____________________ IMPLEMENTATION ____________________

namespace {

std::string hex_escape_u4(unsigned int codepoint) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string    out   = "\\u";
    out += hex[(codepoint >> 12) & 0xF];
    out += hex[(codepoint >> 8) & 0xF];
    out += hex[(codepoint >> 4) & 0xF];
    out += hex[codepoint & 0xF];
    return out;
}

} // namespace

TEST_CASE("String scanning / Exhaustive byte values across SWAR lane positions") {
    // Test every byte value (0..255) at offsets 0..15 to cover the 2-byte peel,
    // all 8 lanes of the first SWAR word, and the second SWAR word / tail.
    for (std::size_t lane = 0; lane < 16; ++lane) {
        for (unsigned int byte_val = 0; byte_val < 256; ++byte_val) {
            std::string raw(20, 'a');
            raw[lane] = static_cast<char>(byte_val);

            // 1. Serialization escaping parity against byte-by-byte specification.
            const std::string serialized = json::Node(raw).to_string(json::Format::MINIMIZED);
            std::string       expected   = "\"";
            for (char ch : raw) {
                switch (ch) {
                case '"': expected += "\\\""; break;
                case '\\': expected += "\\\\"; break;
                case '\b': expected += "\\b"; break;
                case '\f': expected += "\\f"; break;
                case '\n': expected += "\\n"; break;
                case '\r': expected += "\\r"; break;
                case '\t': expected += "\\t"; break;
                default: expected += ch; break;
                }
            }
            expected += '"';
            CHECK(serialized == expected);

            // 2. Parser behavior on unescaped bytes inside a JSON string literal.
            const std::string json_literal = "\"" + raw + "\"";
            if (byte_val < 0x20) {
                // Unescaped ASCII control characters must be rejected.
                CHECK_THROWS(static_cast<void>(json::from_string(json_literal)));
                // Escaped as \u00XX they must round-trip to the exact byte.
                std::string escaped_json = "\"";
                escaped_json.append(lane, 'a');
                escaped_json += hex_escape_u4(byte_val);
                escaped_json.append(raw.size() - lane - 1, 'a');
                escaped_json += '"';
                CHECK(json::from_string(escaped_json).get_string() == raw);
            } else if (byte_val == static_cast<unsigned int>('"')) {
                // Unescaped quote terminates the string early, leaving trailing symbols.
                CHECK_THROWS(static_cast<void>(json::from_string(json_literal)));
                CHECK(json::from_string(serialized).get_string() == raw);
            } else if (byte_val == static_cast<unsigned int>('\\')) {
                // Unescaped backslash followed by 'a' is an invalid escape sequence.
                CHECK_THROWS(static_cast<void>(json::from_string(json_literal)));
                CHECK(json::from_string(serialized).get_string() == raw);
            } else {
                // Plain printable ASCII and UTF-8 high bytes (>= 0x80) pass through unchanged.
                CHECK(json::from_string(json_literal).get_string() == raw);
            }
        }
    }
}

TEST_CASE("String scanning / Boundary lengths and escape-dense strings") {
    // Boundary lengths 0..64 crossing 0, 1, 2 (peel), 8, 10, 16, 18, 24, 32, 64.
    std::string pattern;
    for (std::size_t i = 0; i < 64; ++i) pattern += static_cast<char>('a' + (i % 26));

    for (std::size_t len = 0; len <= pattern.size(); ++len) {
        const std::string sub = pattern.substr(0, len);
        const std::string min = json::Node(sub).to_string(json::Format::MINIMIZED);
        CHECK(min == "\"" + sub + "\"");
        CHECK(json::from_string(min).get_string() == sub);

        // With an escape at the very end of the string (tests exact tail boundary).
        const std::string with_tail_esc = sub + "\n";
        const std::string min_tail      = json::Node(with_tail_esc).to_string(json::Format::MINIMIZED);
        CHECK(min_tail == "\"" + sub + "\\n\"");
        CHECK(json::from_string(min_tail).get_string() == with_tail_esc);
    }

    // Escape-dense string (every second byte escaped, all 7 serialized escapes + \/ + \u).
    const std::string dense_json = R"("a\"b\\c\/d\be\ff\ng\rh\ti\u0041\uD83D\uDE00")";
    const auto        parsed     = json::from_string(dense_json);
    const std::string expected   = std::string("a\"b\\c/d\be\ff\ng\rh\tiA\xF0\x9F\x98\x80");
    CHECK(parsed.get_string() == expected);
    CHECK(json::from_string(parsed.to_string(json::Format::MINIMIZED)).get_string() == expected);
}

TEST_CASE("Parser / Duplicate keys, whitespace, recursion limit, and non-finite numbers") {
    // Duplicate keys: first key wins while subsequent duplicate values are still syntax-validated.
    const auto dup = json::from_string(R"({"k": 1, "k": [2, 3], "other": "ok"})");
    CHECK(dup.at("k").get_number() == 1.0);
    CHECK(dup.at("other").get_string() == "ok");
    CHECK_THROWS(static_cast<void>(json::from_string(R"({"k": 1, "k": invalid})")));

    // Whitespace variants (space, tab, CR, LF) and empty containers in MINIMIZED and PRETTY modes.
    const auto ws = json::from_string(
        " \t\r\n { \t\n \"empty_obj\" : { } , \"empty_arr\" : [ ] , \"flags\" : [ true , false , null ] } \r\n ");
    CHECK(ws.to_string(json::Format::MINIMIZED) == R"({"empty_arr":[],"empty_obj":{},"flags":[true,false,null]})");
    CHECK(json::from_string(ws.to_string(json::Format::PRETTY)).to_string(json::Format::MINIMIZED) ==
          ws.to_string(json::Format::MINIMIZED));

    // Transparent string_view lookup on contains() and value_or().
    const std::string_view key_view = "empty_obj";
    const std::string_view miss_key = "missing_key";
    CHECK(ws.contains(key_view));
    CHECK(!ws.contains(miss_key));
    CHECK(dup.value_or(std::string_view("k"), -1.0) == 1.0);
    CHECK(dup.value_or(miss_key, -1.0) == -1.0);

    // Recursion limit enforcement for both nested arrays and nested objects.
    CHECK_NOTHROW(static_cast<void>(json::from_string("[[[[]]]]", 3)));
    CHECK_THROWS(static_cast<void>(json::from_string("[[[[[]]]]]", 3)));
    CHECK_NOTHROW(static_cast<void>(json::from_string(R"({"a":{"b":{"c":1}}})", 3)));
    CHECK_THROWS(static_cast<void>(json::from_string(R"({"a":{"b":{"c":{"d":1}}}})", 3)));

    // Non-finite numbers serialize as quoted strings per utl::json contract.
    const json::Node  inf_node(std::numeric_limits<double>::infinity());
    const std::string inf_str = inf_node.to_string(json::Format::MINIMIZED);
    CHECK(inf_str.front() == '"');
    CHECK(inf_str.back() == '"');
}
