// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~ DmitriBogdanov/UTL ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
//
// Module:        utl::json
// Documentation: https://github.com/DmitriBogdanov/UTL/blob/master/docs/module_json.md
// Source repo:   https://github.com/DmitriBogdanov/UTL
//
// This project is licensed under the MIT License
//
// ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

#if !defined(UTL_PICK_MODULES) || defined(UTL_MODULE_JSON)

#ifndef utl_json_headerguard
#define utl_json_headerguard

#define UTL_JSON_VERSION_MAJOR 1
#define UTL_JSON_VERSION_MINOR 1
#define UTL_JSON_VERSION_PATCH 5

// _______________________ INCLUDES _______________________

#include <array>            // array<>, size_t
#include <charconv>         // to_chars(), from_chars(), errc
#include <cmath>            // isfinite()
#include <cstdint>          // uint8_t, uint16_t, uint32_t, uint64_t
#include <cstring>          // memcpy()
#include <filesystem>       // create_directories()
#include <fstream>          // ifstream, ofstream
#include <initializer_list> // initializer_list<>
#include <limits>           // numeric_limits<>::max_digits10, numeric_limits<>::max_exponent10
#include <map>              // map<>
#include <stdexcept>        // runtime_error
#include <string>           // string
#include <string_view>      // string_view
#include <type_traits>      // enable_if<>, is_convertible<>, is_same<>, conjunction<>, disjunction<>, negation<>, ...
#include <utility>          // move(), declval<>()
#include <variant>          // variant<>
#include <vector>           // vector<>

// ____________________ DEVELOPER DOCS ____________________

// Reasonably simple (discounting reflection) DOM parser / serializer, doesn't use any intrinsics or compiler-specific
// stuff. Unlike some other implementations, doesn't include the tokenizing step - we parse everything in a single 1D
// scan over the data, constructing recursive JSON struct on the fly. The main reason we can do this so easily is
// due to a nice quirk of JSON: when parsing nodes, we can always determine node type based on a single first
// character, see 'Parser::parse_node()'.
//
// Struct reflection is implemented through macros - alternative way would be to use templates with __PRETTY_FUNCTION__
// (or __FUNCSIG__) and do some constexpr string parsing to perform "magic" reflection without requiring macros, but
// that relies on the implementation-defined format of those strings and adds quite a lot more complexity.
// 'nlohmann_json' provides similar macros but also has a way of specializing things manually.
//
// Proper type traits and 'if constexpr' recursive introspection are a key to making APIs that can convert stuff
// between JSON and other types seamlessly, which is exactly what we do here, it even accounts for reflection.

// ____________________ IMPLEMENTATION ____________________

// ======================================
// --- libc++ 'from_chars()' fallback ---
// ======================================

// Problem:
//
// libc++ is extremely behind on C++17 support and doesn't provide floating point 'std::from_chars()' until version 20
// (which was released in 2025), we need a thread-safe locale-neutral fallback for it. This is mostly a MacOS issue.
//
// All float parsing functions before <charconv> are locale-dependent, the only way to have thread safety is through a
// specific 'std::istringstream' usage with a locally imbued locale. This is extremely slow and gives up roundtrip, but
// this is necessary to support MacOS. A "proper" solution would be to include a <charconv> reimplementation, but doing
// this would ~quadruple the size of the library and introduce some licensing questions.

#if defined(_LIBCPP_VERSION) && _LIBCPP_VERSION < 200000
#define UTL_JSON_FROM_CHARS_FALLBACK
#endif

#ifdef UTL_JSON_FROM_CHARS_FALLBACK
#include <locale>  // locale::classic()
#include <sstream> // istringstream
#endif

namespace utl::json::impl {

// =====================
// --- Unicode stuff ---
// =====================

// Codepoint conversion function. We could use <codecvt> to do the same in a few lines,
// but <codecvt> was marked for deprecation in C++17 and fully removed in C++26, as of now
// there is no standard library replacement so we have to roll our own. This is likely to
// be more performant too due to not having any redundant locale handling.
//
// The function was tested for all valid codepoints (from U+0000 to U+10FFFF)
// against the <codecvt> implementation and proved to be exactly the same.
//
// Codepoint <-> UTF-8 conversion table (see https://en.wikipedia.org/wiki/UTF-8):
//
// | Codepoint range      | Byte 1   | Byte 2   | Byte 3   | Byte 4   |
// |----------------------|----------|----------|----------|----------|
// | U+0000   to U+007F   | 0eeeffff |          |          |          |
// | U+0080   to U+07FF   | 110dddee | 10eeffff |          |          |
// | U+0800   to U+FFFF   | 1110cccc | 10ddddee | 10eeffff |          |
// | U+010000 to U+10FFFF | 11110abb | 10bbcccc | 10ddddee | 10eeffff |
//
// Characters 'a', 'b', 'c', 'd', 'e', 'f' correspond to the bits taken from the codepoint 'U+ABCDEF'
// (each letter in a codepoint is a hex corresponding to 4 bits, 6 positions => 24 bits of info).
// In terms of C++ 'U+ABCDEF' codepoints can be expressed as an integer hex-literal '0xABCDEF'.
//
inline bool codepoint_to_utf8(std::string& destination, std::uint32_t cp) {
    // returns success so we can handle the error message inside the parser itself

    std::array<char, 4> buffer;
    std::size_t         count;

    // 1-byte ASCII (codepoints U+0000 to U+007F)
    if (cp <= 0x007F) {
        buffer[0] = static_cast<char>(cp);
        count     = 1;
    }
    // 2-byte unicode (codepoints U+0080 to U+07FF)
    else if (cp <= 0x07FF) {
        buffer[0] = static_cast<char>(((cp >> 6) & 0x1F) | 0xC0);
        buffer[1] = static_cast<char>(((cp >> 0) & 0x3F) | 0x80);
        count     = 2;
    }
    // 3-byte unicode (codepoints U+0800 to U+FFFF)
    else if (cp <= 0xFFFF) {
        buffer[0] = static_cast<char>(((cp >> 12) & 0x0F) | 0xE0);
        buffer[1] = static_cast<char>(((cp >> 6) & 0x3F) | 0x80);
        buffer[2] = static_cast<char>(((cp >> 0) & 0x3F) | 0x80);
        count     = 3;
    }
    // 4-byte unicode (codepoints U+010000 to U+10FFFF)
    else if (cp <= 0x10FFFF) {
        buffer[0] = static_cast<char>(((cp >> 18) & 0x07) | 0xF0);
        buffer[1] = static_cast<char>(((cp >> 12) & 0x3F) | 0x80);
        buffer[2] = static_cast<char>(((cp >> 6) & 0x3F) | 0x80);
        buffer[3] = static_cast<char>(((cp >> 0) & 0x3F) | 0x80);
        count     = 4;
    }
    // invalid codepoint
    else {
        return false;
    }

    destination.append(buffer.data(), count);
    return true;
}

// JSON '\u' escapes use UTF-16 surrogate pairs to encode codepoints outside of basic multilingual plane,
// see https://unicodebook.readthedocs.io/unicode_encodings.html
//     https://en.wikipedia.org/wiki/UTF-16
[[nodiscard]] constexpr std::uint32_t utf16_pair_to_codepoint(std::uint16_t high, std::uint16_t low) noexcept {
    return 0x10000 + ((high & 0x03FF) << 10) + (low & 0x03FF);
}

[[nodiscard]] inline std::string utf8_replace_non_ascii(std::string str, char replacement_char) noexcept {
    for (auto& e : str)
        if (static_cast<std::uint8_t>(e) > 127) e = replacement_char;
    return str;
}

// This seems the to be the fastest way of reading a text file
// into 'std::string' without invoking OS-specific methods
// See this StackOverflow thread:
// https://stackoverflow.com/questions/32169936/optimal-way-of-reading-a-complete-file-to-a-string-using-fstream
// And attached benchmarks:
// https://github.com/Sqeaky/CppFileToStringExperiments
[[nodiscard]] inline std::string read_file_to_string(const std::string& path) {
    using namespace std::string_literals;

    std::ifstream file(path, std::ios::ate | std::ios::binary); // open file and immediately seek to the end
    // opening file as binary allows us to skip pointless newline re-encoding
    if (!file.good()) throw std::runtime_error("Could not open file {"s + path + "."s);

    const auto file_size = file.tellg(); // returns cursor pos, which is the end of file
    file.seekg(std::ios::beg);           // seek to the beginning
    std::string chars(file_size, 0);     // allocate string of appropriate size
    file.read(chars.data(), file_size);  // read into the string
    return chars;
}

template <class T>
[[nodiscard]] constexpr int log10_ceil(T num) noexcept {
    return num < 10 ? 1 : 1 + log10_ceil(num / 10);
}

[[nodiscard]] inline std::string pretty_error(std::size_t cursor, const std::string& chars) {
    // Special case for empty buffers
    if (chars.empty()) return "";

    // "Normalize" cursor if it's at the end of the buffer
    if (cursor >= chars.size()) cursor = chars.size() - 1;

    // Get JSON line number
    std::size_t line_number = 1; // don't want to include <algorithm> just for a single std::count()
    for (std::size_t pos = 0; pos < cursor; ++pos)
        if (chars[pos] == '\n') ++line_number;

    // Get contents of the current line
    constexpr std::size_t max_left_width  = 24;
    constexpr std::size_t max_right_width = 24;

    std::size_t line_start = cursor;
    for (; line_start > 0; --line_start)
        if (chars[line_start - 1] == '\n' || cursor - line_start >= max_left_width) break;

    std::size_t line_end = cursor;
    for (; line_end < chars.size() - 1; ++line_end)
        if (chars[line_end + 1] == '\n' || line_end - cursor >= max_right_width) break;

    const std::string_view line_contents(chars.data() + line_start, line_end - line_start + 1);

    // Format output
    const std::string line_prefix =
        "Line " + std::to_string(line_number) + ": "; // fits into SSO buffer in almost all cases

    std::string res;
    res.reserve(7 + 2 * line_prefix.size() + 2 * line_contents.size());

    res += '\n';
    res += line_prefix;
    res += utf8_replace_non_ascii(std::string(line_contents), '?');
    res += '\n';
    res.append(line_prefix.size(), ' ');
    res.append(cursor - line_start, '-');
    res += '^';
    res.append(line_end - cursor, '-');
    res += " [!]";

    // Note:
    // To properly align cursor in the error message we would need to count "visible characters" in a UTF-8
    // string, properly iterating over grapheme clusters is a very complex task, usually done by a dedicated
    // library. We could just count codepoints, but that wouldn't account for combining characters. To prevent
    // error message from being misaligned we can just replace all non-ascii symbols with '?', this way errors
    // might be less pretty, but they will reliably show the true location of the error.

    return res;
}

// ===================
// --- Type traits ---
// ===================

#define utl_json_define_trait(trait_name_, ...)                                                                        \
    template <class T, class = void>                                                                                   \
    struct trait_name_ : std::false_type {};                                                                           \
                                                                                                                       \
    template <class T>                                                                                                 \
    struct trait_name_<T, std::void_t<decltype(__VA_ARGS__)>> : std::true_type {};                                     \
                                                                                                                       \
    template <class T>                                                                                                 \
    constexpr bool trait_name_##_v = trait_name_<T>::value

utl_json_define_trait(has_begin, std::declval<std::decay_t<T>>().begin());
utl_json_define_trait(has_end, std::declval<std::decay_t<T>>().end());
utl_json_define_trait(has_input_it, std::next(std::declval<T>().begin()));

utl_json_define_trait(has_key_type, std::declval<typename std::decay_t<T>::key_type>());
utl_json_define_trait(has_mapped_type, std::declval<typename std::decay_t<T>::mapped_type>());

#undef utl_json_define_trait

// Workaround for 'static_assert(false)' making program ill-formed even when placed inside an 'if constexpr'
// branch that never compiles. 'static_assert(always_false_v<T)' on the other hand doesn't,
// which means we can use it to mark branches that should never compile.
template <class>
constexpr bool always_false_v = false;

// =================
// --- Map-macro ---
// =================

// This is an implementation of a classic map-macro that applies function-macro to all
// elements of __VA_ARGS__, it looks much uglier than usual because we have to prefix
// everything with verbose 'utl_json_', but that's the price of avoiding name collisions.
//
// Created by William Swanson in 2012 and declared as public domain.
//
// Macro supports up to 365 arguments. We will need it for structure reflection.

#define utl_json_eval_0(...) __VA_ARGS__
#define utl_json_eval_1(...) utl_json_eval_0(utl_json_eval_0(utl_json_eval_0(__VA_ARGS__)))
#define utl_json_eval_2(...) utl_json_eval_1(utl_json_eval_1(utl_json_eval_1(__VA_ARGS__)))
#define utl_json_eval_3(...) utl_json_eval_2(utl_json_eval_2(utl_json_eval_2(__VA_ARGS__)))
#define utl_json_eval_4(...) utl_json_eval_3(utl_json_eval_3(utl_json_eval_3(__VA_ARGS__)))
#define utl_json_eval(...) utl_json_eval_4(utl_json_eval_4(utl_json_eval_4(__VA_ARGS__)))

#define utl_json_map_end(...)
#define utl_json_map_out
#define utl_json_map_comma ,

#define utl_json_map_get_end_2() 0, utl_json_map_end
#define utl_json_map_get_end_1(...) utl_json_map_get_end_2
#define utl_json_map_get_end(...) utl_json_map_get_end_1
#define utl_json_map_next_0(test, next, ...) next utl_json_map_out
#define utl_json_map_next_1(test, next) utl_json_map_next_0(test, next, 0)
#define utl_json_map_next(test, next) utl_json_map_next_1(utl_json_map_get_end test, next)

#define utl_json_map_0(f, x, peek, ...) f(x) utl_json_map_next(peek, utl_json_map_1)(f, peek, __VA_ARGS__)
#define utl_json_map_1(f, x, peek, ...) f(x) utl_json_map_next(peek, utl_json_map_0)(f, peek, __VA_ARGS__)

// Resulting macro, applies the function macro 'f' to each of the remaining parameters
#define utl_json_map(f, ...)                                                                                           \
    utl_json_eval(utl_json_map_1(f, __VA_ARGS__, ()()(), ()()(), ()()(), 0)) static_assert(true)

// ===================================
// --- JSON type conversion traits ---
// ===================================

template <class T>
using object_type_impl = std::map<std::string, T, std::less<>>;
// 'std::less<>' makes map transparent, which means we can use 'find()' for 'std::string_view' keys
template <class T>
using array_type_impl  = std::vector<T>;
using string_type_impl = std::string;
using number_type_impl = double;
using bool_type_impl   = bool;
struct null_type_impl {
    [[nodiscard]] bool operator==(const null_type_impl&) const noexcept {
        return true;
    } // so we can check 'Null == Null'
};

// Note:
// It is critical that 'object_type_impl' can be instantiated with incomplete type 'T'.
// This allows us to declare recursive classes like this:
//
//    'struct Recursive { std::map<std::string, Recursive> data; }'
//
// Technically, there is nothing stopping any dynamically allocated container from supporting
// incomplete types, since dynamic allocation inherently means pointer indirection at some point,
// which makes 'sizeof(Container)' independent of 'T'.
//
// This requirement was only standardized for 'std::vector' and 'std::list' due to ABI breaking concerns.
// 'std::map' is not required to support incomplete types by the standard, however in practice it does support them
// on all compilers that I know of. Several other JSON libraries seem to rely on the same behaviour without any issues.
// The same cannot be said about 'std::unordered_map', which is why we don't use it.
//
// We could make a more pedantic choice and add a redundant level of indirection, but that both complicates
// implementation needlessly and reduces performance. A perfect solution would be to write our own map implementation
// tailored for JSON use cases and providing explicit support for heterogeneous lookup and incomplete types, but that
// alone would be grander in scale than this entire parser for a mostly non-critical benefit.

struct dummy_type {};

// 'possible_value_type<T>::value' evaluates to:
//    - 'T::value_type' if 'T' has 'value_type'
//    - 'dummy_type' otherwise
template <class T, class = void>
struct possible_value_type {
    using type = dummy_type;
};

template <class T>
struct possible_value_type<T, std::void_t<decltype(std::declval<typename std::decay_t<T>::value_type>())>> {
    using type = typename T::value_type;
};

// 'possible_mapped_type<T>::value' evaluates to:
//    - 'T::mapped_type' if 'T' has 'mapped_type'
//    - 'dummy_type' otherwise
template <class T, class = void>
struct possible_mapped_type {
    using type = dummy_type;
};

template <class T>
struct possible_mapped_type<T, std::void_t<decltype(std::declval<typename std::decay_t<T>::mapped_type>())>> {
    using type = typename T::mapped_type;
};
// these type traits are a key to checking properties of 'T::value_type' & 'T::mapped_type' for a 'T' which may
// or may not have them (which is exactly the case with recursive traits that we're going to use later to deduce
// convertibility to recursive JSON). 'dummy_type' here is necessary to end the recursion of 'std::disjunction'

#define utl_json_type_trait_conjunction(trait_name_, ...)                                                              \
    template <class T>                                                                                                 \
    struct trait_name_ : std::conjunction<__VA_ARGS__> {};                                                             \
                                                                                                                       \
    template <class T>                                                                                                 \
    constexpr bool trait_name_##_v = trait_name_<T>::value

#define utl_json_type_trait_disjunction(trait_name_, ...)                                                              \
    template <class T>                                                                                                 \
    struct trait_name_ : std::disjunction<__VA_ARGS__> {};                                                             \
                                                                                                                       \
    template <class T>                                                                                                 \
    constexpr bool trait_name_##_v = trait_name_<T>::value

// Note:
// The reason we use 'struct trait_name : std::conjunction<...>' instead of 'using trait_name = std::conjunction<...>'
// is because 1st option allows for recursive type traits, while 'using' syntax doesn't. We have some recursive type
// traits here in form of 'is_json_type_convertible<>', which expands over the 'T' checking that 'T', 'T::value_type'
// (if exists), 'T::mapped_type' (if exists) and their other layered value/mapped types are all satisfying the
// necessary convertibility trait. This allows us to make a trait which fully deduces whether some
// complex datatype can be converted to a JSON recursively.

utl_json_type_trait_conjunction(is_object_like, has_begin<T>, has_end<T>, has_key_type<T>, has_mapped_type<T>);
utl_json_type_trait_conjunction(is_array_like, has_begin<T>, has_end<T>, has_input_it<T>);
utl_json_type_trait_conjunction(is_string_like, std::is_convertible<T, std::string_view>);
utl_json_type_trait_conjunction(is_numeric_like, std::is_convertible<T, number_type_impl>);
utl_json_type_trait_conjunction(is_bool_like, std::is_same<T, bool_type_impl>);
utl_json_type_trait_conjunction(is_null_like, std::is_same<T, null_type_impl>);

utl_json_type_trait_disjunction(is_directly_json_convertible, is_string_like<T>, is_numeric_like<T>, is_bool_like<T>,
                                is_null_like<T>);

utl_json_type_trait_conjunction(
    is_json_convertible,
    std::disjunction<
        // either the type itself is convertible
        is_directly_json_convertible<T>,
        // ... or it's an array of convertible elements
        std::conjunction<is_array_like<T>, is_json_convertible<typename possible_value_type<T>::type>>,
        // ... or it's an object of convertible elements
        std::conjunction<is_object_like<T>, is_json_convertible<typename possible_mapped_type<T>::type>>>,
    // end recursion by short-circuiting conjunction with 'false' once we arrive to '_dummy_type',
    // arriving here means the type isn't convertible to JSON
    std::negation<std::is_same<T, dummy_type>>);

#undef utl_json_type_trait_conjunction
#undef utl_json_type_trait_disjunction

// ==================
// --- Node class ---
// ==================

enum class Format : std::uint8_t { PRETTY, MINIMIZED };

class Node;
struct Parser;
template <bool prettify>
inline void serialize_json_recursion(const Node& node, std::string& chars, unsigned int indent_level = 0,
                                     bool skip_first_indent = false);
inline void serialize_json_to_buffer(std::string& chars, const Node& node, Format format);

class Node {
    friend struct Parser;
    template <bool prettify>
    friend void serialize_json_recursion(const Node& node, std::string& chars, unsigned int indent_level,
                                         bool skip_first_indent);

public:
    using object_type = object_type_impl<Node>;
    using array_type  = array_type_impl<Node>;
    using string_type = string_type_impl;
    using number_type = number_type_impl;
    using bool_type   = bool_type_impl;
    using null_type   = null_type_impl;

private:
    using variant_type = std::variant<null_type, object_type, array_type, string_type, number_type, bool_type>;
    // 'null_type' should go first to ensure default-initialization creates 'null' nodes

    variant_type data{};

public:
    // -- Getters --
    // -------------

    template <class T>
    [[nodiscard]] T& get() {
        return std::get<T>(this->data);
    }

    template <class T>
    [[nodiscard]] const T& get() const {
        return std::get<T>(this->data);
    }

    [[nodiscard]] object_type& get_object() { return this->get<object_type>(); }
    [[nodiscard]] array_type&  get_array() { return this->get<array_type>(); }
    [[nodiscard]] string_type& get_string() { return this->get<string_type>(); }
    [[nodiscard]] number_type& get_number() { return this->get<number_type>(); }
    [[nodiscard]] bool_type&   get_bool() { return this->get<bool_type>(); }
    [[nodiscard]] null_type&   get_null() { return this->get<null_type>(); }

    [[nodiscard]] const object_type& get_object() const { return this->get<object_type>(); }
    [[nodiscard]] const array_type&  get_array() const { return this->get<array_type>(); }
    [[nodiscard]] const string_type& get_string() const { return this->get<string_type>(); }
    [[nodiscard]] const number_type& get_number() const { return this->get<number_type>(); }
    [[nodiscard]] const bool_type&   get_bool() const { return this->get<bool_type>(); }
    [[nodiscard]] const null_type&   get_null() const { return this->get<null_type>(); }

    template <class T>
    [[nodiscard]] bool is() const noexcept {
        return std::holds_alternative<T>(this->data);
    }

    [[nodiscard]] bool is_object() const noexcept { return this->is<object_type>(); }
    [[nodiscard]] bool is_array() const noexcept { return this->is<array_type>(); }
    [[nodiscard]] bool is_string() const noexcept { return this->is<string_type>(); }
    [[nodiscard]] bool is_number() const noexcept { return this->is<number_type>(); }
    [[nodiscard]] bool is_bool() const noexcept { return this->is<bool_type>(); }
    [[nodiscard]] bool is_null() const noexcept { return this->is<null_type>(); }

    template <class T>
    [[nodiscard]] T* get_if() noexcept {
        return std::get_if<T>(&this->data);
    }

    template <class T>
    [[nodiscard]] const T* get_if() const noexcept {
        return std::get_if<T>(&this->data);
    }

    // -- Object methods ---
    // ---------------------

    Node& operator[](std::string_view key) {
        // 'std::map<K, V>::operator[]()' and 'std::map<K, V>::at()' don't support
        // support heterogeneous lookup, we have to reimplement them manually
        if (this->is_null()) this->data = object_type{}; // 'null' converts to objects automatically
        auto& object = this->get_object();
        auto  it     = object.find(key);
        if (it == object.end()) it = object.emplace(key, Node{}).first;
        return it->second;
    }

    [[nodiscard]] const Node& operator[](std::string_view key) const {
        // 'std::map<K, V>::operator[]()' and 'std::map<K, V>::at()' don't support
        // support heterogeneous lookup, we have to reimplement them manually
        const auto& object = this->get_object();
        const auto  it     = object.find(key);
        if (it == object.end())
            throw std::runtime_error("Accessing non-existent key {" + std::string(key) + "} in JSON object.");
        return it->second;
    }

    [[nodiscard]] Node& at(std::string_view key) {
        // Non-const 'operator[]' inserts non-existent keys, '.at()' should throw instead
        auto&      object = this->get_object();
        const auto it     = object.find(key);
        if (it == object.end())
            throw std::runtime_error("Accessing non-existent key {" + std::string(key) + "} in JSON object.");
        return it->second;
    }

    [[nodiscard]] const Node& at(std::string_view key) const { return this->operator[](key); }

    [[nodiscard]] bool contains(std::string_view key) const {
        const auto& object = this->get_object();
        return object.find(key) != object.end();
    }

    template <class T>
    [[nodiscard]] const T& value_or(std::string_view key, const T& else_value) const {
        const auto& object = this->get_object();
        const auto  it     = object.find(key);
        if (it != object.end()) return it->second.get<T>();
        return else_value;
        // same thing as 'this->contains(key) ? json.at(key).get<T>() : else_value' but without a second map lookup
    }

    // -- Array methods ---
    // --------------------

    [[nodiscard]] Node& operator[](std::size_t pos) { return this->get_array()[pos]; }

    [[nodiscard]] const Node& operator[](std::size_t pos) const { return this->get_array()[pos]; }

    [[nodiscard]] Node& at(std::size_t pos) { return this->get_array().at(pos); }

    [[nodiscard]] const Node& at(std::size_t pos) const { return this->get_array().at(pos); }

    void push_back(const Node& node) {
        if (this->is_null()) this->data = array_type{}; // 'null' converts to arrays automatically
        this->get_array().push_back(node);
    }

    void push_back(Node&& node) {
        if (this->is_null()) this->data = array_type{}; // 'null' converts to arrays automatically
        this->get_array().push_back(node);
    }

    // -- Assignment --
    // ----------------

    // Converting assignment
    template <class T, std::enable_if_t<!std::is_same_v<std::decay_t<T>, Node> &&
                                            !std::is_same_v<std::decay_t<T>, object_type> &&
                                            !std::is_same_v<std::decay_t<T>, array_type> &&
                                            !std::is_same_v<std::decay_t<T>, string_type> && is_json_convertible_v<T>,
                                        bool> = true>
    Node& operator=(const T& value) {
        // Don't take types that decay to Node/object/array/string to prevent
        // shadowing native copy/move assignment for those types

        // Several "type-like' characteristics can be true at the same time,
        // to resolve ambiguity we assign the following conversion priority:
        // string > object > array > bool > null > numeric

        if constexpr (is_string_like_v<T>) {
            this->data.emplace<string_type>(value);
        } else if constexpr (is_object_like_v<T>) {
            this->data.emplace<object_type>();
            auto& object = this->get_object();
            for (const auto& [key, val] : value) object[key] = val;
        } else if constexpr (is_array_like_v<T>) {
            this->data.emplace<array_type>();
            auto& array = this->get_array();
            for (const auto& elem : value) array.emplace_back(elem);
        } else if constexpr (is_bool_like_v<T>) {
            this->data.emplace<bool_type>(value);
        } else if constexpr (is_null_like_v<T>) {
            this->data.emplace<null_type>(value);
        } else if constexpr (is_numeric_like_v<T>) {
            this->data.emplace<number_type>(static_cast<number_type>(value));
            // cast silences possible 'size_t' -> 'double' conversion warnings,
            // conversion is deliberate and documented even if it might lose the upper 9 bits
        } else {
            static_assert(always_false_v<T>, "Method is a non-exhaustive visitor of std::variant<>.");
        }

        return *this;
    }

    // "native" copy/move semantics for types that support it
    Node& operator=(const object_type& value) {
        this->data = value;
        return *this;
    }
    Node& operator=(object_type&& value) {
        this->data = std::move(value);
        return *this;
    }

    Node& operator=(const array_type& value) {
        this->data = value;
        return *this;
    }
    Node& operator=(array_type&& value) {
        this->data = std::move(value);
        return *this;
    }

    Node& operator=(const string_type& value) {
        this->data = value;
        return *this;
    }
    Node& operator=(string_type&& value) {
        this->data = std::move(value);
        return *this;
    }

    // Support for 'std::initializer_list' type deduction,
    // (otherwise the call is ambiguous)
    template <class T>
    Node& operator=(std::initializer_list<T> ilist) {
        // We can't just do 'return *this = array_type(value);' because compiler doesn't realize it can
        // convert 'std::initializer_list<T>' to 'std::vector<Node>' for all 'T' convertible to 'Node',
        // we have to invoke 'Node()' constructor explicitly (here it happens in 'emplace_back()')
        array_type array_value;
        array_value.reserve(ilist.size());
        for (const auto& e : ilist) array_value.emplace_back(e);
        this->data = std::move(array_value);
        return *this;
    }

    template <class T>
    Node& operator=(std::initializer_list<std::initializer_list<T>> ilist) {
        // Support for 2D brace initialization
        array_type array_value;
        array_value.reserve(ilist.size());
        for (const auto& e : ilist) {
            array_value.emplace_back();
            array_value.back() = e;
        }
        // uses 1D 'operator=(std::initializer_list<T>)' to fill each node of the array
        this->data = std::move(array_value);
        return *this;
    }

    template <class T>
    Node& operator=(std::initializer_list<std::initializer_list<std::initializer_list<T>>> ilist) {
        // Support for 3D brace initialization
        // it's dumb, but it works
        array_type array_value;
        array_value.reserve(ilist.size());
        for (const auto& e : ilist) {
            array_value.emplace_back();
            array_value.back() = e;
        }
        // uses 2D 'operator=(std::initializer_list<std::initializer_list<T>>)' to fill each node of the array
        this->data = std::move(array_value);
        return *this;
    }

    // we assume no reasonable person would want to type a 4D+ array as 'std::initializer_list<>',
    // if they really want to they can specify the type of the top layer and still be fine

    // -- Constructors --
    // ------------------

    Node& operator=(const Node&) = default;
    Node& operator=(Node&&)      = default;

    Node()            = default;
    Node(const Node&) = default;
    Node(Node&&)      = default;
    // Note:
    // We suffer a lot if 'object_type' move-constructor is not marked 'noexcept', if that's the case
    // 'Node' move-constructor doesn't get 'noexcept' either which means `std::vector<Node>` will copy
    // nodes instead of moving when it grows. 'std::map' is NOT required to be noexcept by the standard
    // but it is marked as such in both 'libc++' and 'libstdc++', 'VS' stdlib lacks behind in that regard.
    // See noexcept status summary here: http://howardhinnant.github.io/container_summary.html

    // Converting ctor
    template <class T, std::enable_if_t<!std::is_same_v<std::decay_t<T>, Node> &&
                                            !std::is_same_v<std::decay_t<T>, object_type> &&
                                            !std::is_same_v<std::decay_t<T>, array_type> &&
                                            !std::is_same_v<std::decay_t<T>, string_type> && is_json_convertible_v<T>,
                                        bool> = true>
    Node(const T& value) {
        *this = value;
    }

    Node(const object_type& value) : data(value) {}
    Node(object_type&& value) : data(std::move(value)) {}
    Node(const array_type& value) : data(value) {}
    Node(array_type&& value) : data(std::move(value)) {}
    Node(std::string_view value) : data(std::in_place_type<string_type>, value) {}
    Node(const string_type& value) : data(value) {}
    Node(string_type&& value) : data(std::move(value)) {}
    Node(number_type value) noexcept : data(value) {}
    Node(bool_type value) noexcept : data(value) {}
    Node(null_type value) noexcept : data(value) {}

    // --- JSON Serializing public API ---
    // -----------------------------------

    [[nodiscard]] std::string to_string(Format format = Format::PRETTY) const {
        std::string buffer;
        serialize_json_to_buffer(buffer, *this, format);
        return buffer;
    }

    void to_file(const std::string& filepath, Format format = Format::PRETTY) const {
        const auto chars = this->to_string(format);

        const std::filesystem::path path = filepath;
        if (path.has_parent_path() && !std::filesystem::exists(path.parent_path()))
            std::filesystem::create_directories(std::filesystem::path(filepath).parent_path());
        // no need to do an OS call in a trivial case, some systems might also have limited permissions
        // on directory creation and calling 'create_directories()' straight up will cause them to error
        // even when there is no need to actually perform directory creation because it already exists

        // if user doesn't want to pay for 'create_directories()' call (which seems to be inconsequential
        // on my benchmarks) they can always use 'std::ofstream' and 'to_string()' to export manually

        std::ofstream(filepath).write(chars.data(), chars.size());
        // maybe a little faster than doing 'std::ofstream(filepath) << node.to_string(format)'
    }

    // --- Reflection ---
    // ------------------

    template <class T>
    [[nodiscard]] T to_struct() const {
        static_assert(
            always_false_v<T>,
            "Provided type doesn't have a defined JSON reflection. Use 'UTL_JSON_REFLECT' macro to define one.");
        // compile-time protection against calling 'to_struct()' on types that don't have reflection,
        // we can also provide a proper error message here
        return {};
        // this is needed to silence "no return in a function" warning that appears even if this specialization
        // (which by itself should cause a compile error) doesn't get compiled

        // specializations of this template that will actually perform the conversion will be defined by
        // macros outside the class body, this is a perfectly legal thing to do, even if unintuitive compared
        // to non-template members, see https://en.cppreference.com/w/cpp/language/member_template
    }
};

// Public typedefs
using Object = Node::object_type;
using Array  = Node::array_type;
using String = Node::string_type;
using Number = Node::number_type;
using Bool   = Node::bool_type;
using Null   = Node::null_type;

// =====================
// --- Lookup Tables ---
// =====================

constexpr std::uint8_t u8(char value) { return static_cast<std::uint8_t>(value); }

constexpr std::size_t number_of_char_values = 256;

// Lookup table used to check if number should be escaped and get a replacement char at the same time.
// This allows us to replace multiple checks and if's with a single array lookup.
//
// Instead of:
//    if (c == '"') { chars += '"' }
//    ...
//    else if (c == '\t') { chars += 't' }
// we get:
//    if (const char replacement = lookup_serialized_escaped_chars[u8(c)]) { chars += replacement; }
//
// which ends up being a bit faster and also nicer.
//
// Note:
// It is important that we explicitly cast to 'uint8_t' when indexing, depending on the platform 'char' might
// be either signed or unsigned, we don't want our array to be indexed at '-71'. While we can reasonably expect
// ASCII encoding on the platform (which would put all char literals that we use into the 0-127 range) other chars
// might still be negative. This shouldn't have any cost as trivial int casts like these involve no runtime logic.
//
constexpr std::array<char, number_of_char_values> lookup_serialized_escaped_chars = [] {
    std::array<char, number_of_char_values> res{};
    // default-initialized chars get initialized to '\0',
    // ('\0' == 0) is mandated by the standard, which is why we can use it inside an 'if' condition
    res[u8('"')]  = '"';
    res[u8('\\')] = '\\';
    // res[u8('/')]  = '/'; escaping forward slash in JSON is allowed, but redundant
    res[u8('\b')] = 'b';
    res[u8('\f')] = 'f';
    res[u8('\n')] = 'n';
    res[u8('\r')] = 'r';
    res[u8('\t')] = 't';
    return res;
}();

// Lookup table used to determine "insignificant whitespace" characters when
// skipping whitespace during parser. Seems to be either similar or marginally
// faster in performance than a regular condition check.
//
// "Insignificant whitespace" according to the JSON spec:
//    https://ecma-international.org/wp-content/uploads/ECMA-404.pdf
//
// constitutes following symbols:
//    - Whitespace      (aka ' ' )
//    - Tabs            (aka '\t')
//    - Carriage return (aka '\r')
//    - Newline         (aka '\n')
//
constexpr std::array<bool, number_of_char_values> lookup_whitespace_chars = [] {
    std::array<bool, number_of_char_values> res{};
    res[u8(' ')]  = true;
    res[u8('\t')] = true;
    res[u8('\r')] = true;
    res[u8('\n')] = true;
    return res;
}();

// Lookup table marking bytes that terminate a plain JSON string run:
// ASCII control characters (0x00..0x1F), double quote ('"'), and backslash ('\\').
// Every character requiring escaping during serialization is also in this set.
constexpr std::array<bool, number_of_char_values> lookup_string_special_chars = [] {
    std::array<bool, number_of_char_values> res{};
    for (std::uint8_t i = 0; i < 0x20; ++i) res[i] = true;
    res[u8('"')]  = true;
    res[u8('\\')] = true;
    return res;
}();

// Scans 'data[pos..size)' for the first byte in {0x00..0x1F, '"', '\\'}, returning 'size' if none is found.
//
// SWAR derivation (for an 8-byte word 'w' with byte lanes b_0..b_7 in [0, 255]):
//   - For threshold c in {0x01, 0x20}: '((w - rep(c)) & ~w) & 0x8080...' is 0 iff every lane satisfies b_k >= c.
//     If every b_k >= c, subtraction generates no cross-byte borrow, so each lane is (b_k - c); when b_k < 0x80
//     bit 7 of (b_k - c) is 0, and when b_k >= 0x80 bit 7 of ~b_k is 0. Conversely, at the lowest lane k with
//     b_k < c < 0x80 there is no incoming borrow, so (b_k - c) wraps into [0xE0, 0xFF] (bit 7 = 1) and ~b_k has
//     bit 7 = 1, forcing the masked word non-zero.
//   - Applying c = 0x20 to 'w' detects control bytes (< 0x20); applying c = 0x01 to 'w ^ rep(0x22)' and
//     'w ^ rep(0x5C)' detects '"' and '\\'. Testing only the combined mask against zero and falling back to
//     byte-by-byte inspection on a hit keeps the scan portable across both little-endian and big-endian targets.
[[nodiscard]] inline std::size_t scan_plain_json_string(const char* data, std::size_t pos, std::size_t size) noexcept {
    // 2-byte scalar peel avoids SWAR setup overhead on very short or densely-escaped strings.
    if (pos < size) {
        if (lookup_string_special_chars[u8(data[pos])]) return pos;
        ++pos;
    }
    if (pos < size) {
        if (lookup_string_special_chars[u8(data[pos])]) return pos;
        ++pos;
    }

    constexpr std::uint64_t mask_hi1   = 0x8080808080808080ULL;
    constexpr std::uint64_t rep_01     = 0x0101010101010101ULL;
    constexpr std::uint64_t rep_20     = 0x2020202020202020ULL;
    constexpr std::uint64_t rep_quote  = 0x2222222222222222ULL;
    constexpr std::uint64_t rep_bslash = 0x5C5C5C5C5C5C5C5CULL;

    while (pos + 8 <= size) {
        std::uint64_t word;
        std::memcpy(&word, data + pos, sizeof(word));

        const std::uint64_t bad_ctrl = (word - rep_20) & ~word;
        const std::uint64_t xq       = word ^ rep_quote;
        const std::uint64_t bad_q    = (xq - rep_01) & ~xq;
        const std::uint64_t xb       = word ^ rep_bslash;
        const std::uint64_t bad_b    = (xb - rep_01) & ~xb;

        if (((bad_ctrl | bad_q | bad_b) & mask_hi1) != 0) break;
        pos += 8;
    }

    while (pos < size && !lookup_string_special_chars[u8(data[pos])]) ++pos;
    return pos;
}

// Lookup table used to get an appropriate char for the escaped char in a 2-char JSON escape sequence.
constexpr std::array<char, number_of_char_values> lookup_parsed_escaped_chars = [] {
    std::array<char, number_of_char_values> res{};
    res[u8('"')]  = '"';
    res[u8('\\')] = '\\';
    res[u8('/')]  = '/';
    res[u8('b')]  = '\b';
    res[u8('f')]  = '\f';
    res[u8('n')]  = '\n';
    res[u8('r')]  = '\r';
    res[u8('t')]  = '\t';
    return res;
}();

// ======================================
// --- libc++ 'from_chars()' fallback ---
// ======================================

#ifdef UTL_JSON_FROM_CHARS_FALLBACK
constexpr std::array<bool, number_of_char_values> lookup_numeric_chars = [] {
    std::array<bool, number_of_char_values> res{};
    for (std::uint8_t i = u8('0'); i <= u8('9'); ++i) res[i] = true;
    res[u8('-')] = true;
    res[u8('+')] = true;
    res[u8('e')] = true;
    res[u8('E')] = true;
    res[u8('.')] = true;
    return res;
}();

// Basically the only thread-safe locale-neutral way of parsing floats that doesn't involve a hand-rolled <charconv>
// (which takes approx. 4k lines of rather terse code), VERY slow and doesn't provide <charconv> roundtrip guarantees.
//
// 'stod()' and 'strtod()' are inherently not thread-safe due to their dependence on a global locale with no thread
// safety guarantees, many smaller JSON libs fumble this aspect since it's very easy to miss and produces bugs that
// are difficult to pinpoint. Float parsing situation is rather grim before C++17.
//
// For usage convenience we expose the same API as regular 'from_chars()'.
//
inline std::from_chars_result available_from_chars_impl(const char* first, const char* last, Number& value) {
    const char* cursor = first;
    while (cursor < last && lookup_numeric_chars[u8(*cursor)]) ++cursor; // skip to the first non-numeric char

    std::istringstream iss(std::string(first, cursor));
    iss.imbue(std::locale::classic());
    iss >> value;

    const auto error = (iss && iss.eof()) ? std::errc{} : std::errc::invalid_argument;
    // '.eof()' not set => number wasn't parsed fully (usually due to incorrect format)
    // 'iss' is false   => number parsing encountered an algorithmic issue
    if (error != std::errc{}) return {first, error};
    return {cursor, error};
}
#else
inline std::from_chars_result available_from_chars_impl(const char* first, const char* last, Number& value) {
    return std::from_chars(first, last, value);
}
#endif

// ==========================
// --- JSON Parsing impl. ---
// ==========================

constexpr unsigned int default_recursion_limit = 100;
// this recursion limit applies only to parsing from text, conversions from
// structs & containers are a separate thing and don't really need it as much

struct Parser {
    const std::string& chars;
    const char*        data;
    std::size_t        size;
    std::size_t        cursor = 0;
    unsigned int       recursion_limit;
    unsigned int       recursion_depth = 0;
    // we track recursion depth to handle stack allocation errors
    // (this can be caused malicious inputs with extreme level of nesting, for example, 100k array
    // opening brackets, which would cause huge recursion depth causing the stack to overflow with SIGSEGV)

    // dynamic allocation errors can be handled with regular exceptions through std::bad_alloc

    Parser() = delete;
    Parser(const std::string& chars, unsigned int recursion_limit)
        : chars(chars), data(chars.data()), size(chars.size()), recursion_limit(recursion_limit) {}

    void skip_nonsignificant_whitespace() {
        using namespace std::string_literals;

        if (this->cursor < this->size && !lookup_whitespace_chars[u8(this->data[this->cursor])]) return;

        while (this->cursor < this->size) {
            if (!lookup_whitespace_chars[u8(this->data[this->cursor])]) return;
            ++this->cursor;
        }

        throw std::runtime_error("JSON parser reached the end of buffer at pos "s + std::to_string(this->cursor) +
                                 " while skipping insignificant whitespace segment."s +
                                 pretty_error(this->cursor, this->chars));
    }

    void parse_node(Node& out) {
        using namespace std::string_literals;

        // Node selector assumes it is starting at a significant symbol
        // which is the first symbol of the node to be parsed

        const char c = this->data[this->cursor];

        // Assuming valid JSON, we can determine node type based on a single first character
        if (c == '{') {
            this->parse_object(out);
        } else if (c == '[') {
            this->parse_array(out);
        } else if (c == '"') {
            this->parse_string(out.data.emplace<String>());
        } else if (('0' <= c && c <= '9') || (c == '-')) {
            out.data.emplace<Number>(this->parse_number());
        } else if (c == 't') {
            out.data.emplace<Bool>(this->parse_true());
        } else if (c == 'f') {
            out.data.emplace<Bool>(this->parse_false());
        } else if (c == 'n') {
            this->parse_null();
        } else {
            throw std::runtime_error("JSON node selector encountered unexpected marker symbol {"s +
                                     this->data[this->cursor] + "} at pos "s + std::to_string(this->cursor) +
                                     " (should be one of {0123456789{[\"tfn})."s +
                                     pretty_error(this->cursor, this->chars));
        }

        // Note: using a lookup table instead of an 'if' chain doesn't seem to offer any performance benefits here
    }

    void parse_object_pair(Object& parent) {
        using namespace std::string_literals;

        // Object pair parser assumes it is starting at a '"'

        // Parse pair key
        std::string key; // allocating a string here is fine since we will 'std::move()' it into a map key
        this->parse_string(key);

        // Handle stuff in-between
        this->skip_nonsignificant_whitespace();
        if (this->data[this->cursor] != ':')
            throw std::runtime_error("JSON object node encountered unexpected symbol {"s + this->data[this->cursor] +
                                     "} after the pair key at pos "s + std::to_string(this->cursor) +
                                     " (should be {:})."s + pretty_error(this->cursor, this->chars));
        ++this->cursor; // move past the colon ':'
        this->skip_nonsignificant_whitespace();

        // Parse pair value
        if (++this->recursion_depth > this->recursion_limit)
            throw std::runtime_error("JSON parser has exceeded maximum allowed recursion depth of "s +
                                     std::to_string(this->recursion_limit) +
                                     ". If stated depth wasn't caused by an invalid input, "s +
                                     "recursion limit can be increased in the parser."s);

        // Construct the value node directly inside the map slot to avoid temporary Node move-assignments.
        // Duplicate keys keep the first value (matching 'try_emplace') while still validating the skipped value.
        auto [it, inserted] = parent.try_emplace(std::move(key));
        if (inserted) {
            this->parse_node(it->second);
        } else {
            Node discarded;
            this->parse_node(discarded);
        }

        --this->recursion_depth;

        // Note 1:
        // The question of whether JSON allows duplicate keys is non-trivial but the resulting answer is YES.
        // JSON is governed by 2 standards:
        // 1) ECMA-404 https://ecma-international.org/wp-content/uploads/ECMA-404.pdf
        //    which doesn't say anything about duplicate kys
        // 2) RFC-8259 https://www.rfc-editor.org/rfc/rfc8259
        //    which states "The names within an object SHOULD be unique.",
        //    however as defined in RFC-2119 https://www.rfc-editor.org/rfc/rfc2119:
        //       "SHOULD This word, or the adjective "RECOMMENDED", mean that there may exist valid reasons in
        //       particular circumstances to ignore a particular item, but the full implications must be understood
        //       and carefully weighed before choosing a different course."
        // which means at the end of the day duplicate keys are discouraged, but still valid

        // Note 2:
        // There is no standard specification on which JSON value should be preferred in case of duplicate keys.
        // This is considered implementation detail as per RFC-8259:
        //    "An object whose names are all unique is interoperable in the sense that all software implementations
        //    receiving that object will agree on the name-value mappings. When the names within an object are not
        //    unique, the behavior of software that receives such an object is unpredictable. Many implementations
        //    report the last name/value pair only. Other implementations report an error or fail to parse the object,
        //    and some implementations report all of the name/value pairs, including duplicates."

        // Note 3:
        // We could easily check for duplicate keys since 'std::map<>::emplace()' returns insertion success as a bool
        // (the same isn't true for 'std::map<>::emplace_hint()' which returns just the iterator), however we will
        // not since that goes against the standard

        // Note 4:
        // 'parent.emplace_hint(parent.end(), ...)' can drastically speed up parsing of sorted JSON objects, however
        // since most JSONs in the wild aren't sorted we will resort to a more generic option of regular '.emplace()'
    }

    void parse_object(Node& out) {
        using namespace std::string_literals;

        ++this->cursor; // move past the opening brace '{'

        // Empty object that will accumulate child nodes as we parse them
        auto& object_value = out.data.emplace<Object>();

        // Handle 1st pair
        this->skip_nonsignificant_whitespace();
        if (this->data[this->cursor] != '}') {
            this->parse_object_pair(object_value);
        } else {
            ++this->cursor; // move past the closing brace '}'
            return;
        }

        // Handle other pairs

        // Since we are staring past the first pair, all following pairs are gonna be preceded by a comma.
        //
        // Strictly speaking, commas in objects aren't necessary for decoding a JSON, this is
        // a case of redundant information, included into the format to make it more human-readable.
        // { "key_1":1 "key_1":2 "key_3":"value" } <- enough information to parse without commas.
        //
        // However commas ARE in fact necessary for array parsing. By using commas to detect when we have
        // to parse another pair, we can reuse the same algorithm for both objects pairs and array elements.
        //
        // Doing so also has a benefit of inherently adding comma-presense validation which we would have
        // to do manually otherwise.

        while (this->cursor < this->size) {
            this->skip_nonsignificant_whitespace();
            const char c = this->data[this->cursor];

            if (c == ',') {
                ++this->cursor; // move past the comma ','
                this->skip_nonsignificant_whitespace();
                this->parse_object_pair(object_value);
            } else if (c == '}') {
                ++this->cursor; // move past the closing brace '}'
                return;
            } else {
                throw std::runtime_error(
                    "JSON array node could not find comma {,} or object ending symbol {}} after the element at pos "s +
                    std::to_string(this->cursor) + "."s + pretty_error(this->cursor, this->chars));
            }
        }

        throw std::runtime_error("JSON object node reached the end of buffer while parsing object contents." +
                                 pretty_error(this->cursor, this->chars));
    }

    void parse_array_element(Array& parent) {
        using namespace std::string_literals;

        // Array element parser assumes it is starting at the first symbol of some JSON node

        // Parse pair key
        if (++this->recursion_depth > this->recursion_limit)
            throw std::runtime_error("JSON parser has exceeded maximum allowed recursion depth of "s +
                                     std::to_string(this->recursion_limit) +
                                     ". If stated depth wasn't caused by an invalid input, "s +
                                     "recursion limit can be increased with json::set_recursion_limit()."s);

        this->parse_node(parent.emplace_back());

        --this->recursion_depth;
    }

    void parse_array(Node& out) {
        using namespace std::string_literals;

        ++this->cursor; // move past the opening bracket '['

        // Empty array that will accumulate child nodes as we parse them
        auto& array_value = out.data.emplace<Array>();

        // Handle 1st pair
        this->skip_nonsignificant_whitespace();
        if (this->data[this->cursor] != ']') {
            this->parse_array_element(array_value);
        } else {
            ++this->cursor; // move past the closing bracket ']'
            return;
        }

        // Handle other pairs
        // (the exact same way we do with objects, see the note here)
        while (this->cursor < this->size) {
            this->skip_nonsignificant_whitespace();
            const char c = this->data[this->cursor];

            if (c == ',') {
                ++this->cursor; // move past the comma ','
                this->skip_nonsignificant_whitespace();
                this->parse_array_element(array_value);
            } else if (c == ']') {
                ++this->cursor; // move past the closing bracket ']'
                return;
            } else {
                throw std::runtime_error(
                    "JSON array node could not find comma {,} or array ending symbol {]} after the element at pos "s +
                    std::to_string(this->cursor) + "."s + pretty_error(this->cursor, this->chars));
            }
        }

        throw std::runtime_error("JSON array node reached the end of buffer while parsing object contents." +
                                 pretty_error(this->cursor, this->chars));
    }

    inline std::size_t parse_escaped_unicode_codepoint(std::size_t cursor, std::string& string_value) {
        using namespace std::string_literals;

        // Note 1:
        // 4 hex digits can encode every character in a basic multilingual plane, to properly encode all valid unicode
        // chars 6 digits are needed. If JSON was a bit better we would have a longer escape sequence like '\Uxxxxxx',
        // (the way ECMAScript, Python and C++ do it), but for historical reasons longer codepoints are instead
        // represented using a UTF-16 surrogate pair like this: '\uxxxx\uxxxx'. The way such pair can be distinguished
        // from 2 independent codepoints is by checking a range of the first codepoint: values from 'U+D800' to 'U+DFFF'
        // are reserved for surrogate pairs. This is abhorrent and makes implementation twice as cumbersome, but we
        // gotta to do it in order to be standard-compliant.

        // Note 2:
        // 1st surrogate contains high bits, 2nd surrogate contains low bits.

        const auto throw_parsing_error = [&](std::string_view hex) {
            throw std::runtime_error("JSON string node could not parse unicode codepoint {"s + std::string(hex) +
                                     "} while parsing an escape sequence at pos "s + std::to_string(cursor) + "."s +
                                     pretty_error(cursor, this->chars));
        };

        const auto throw_surrogate_error = [&](std::string_view hex) {
            throw std::runtime_error("JSON string node encountered invalid unicode escape sequence in " +
                                     "second half of UTF-16 surrogate pair starting at {"s + std::string(hex) +
                                     "} while parsing an escape sequence at pos "s + std::to_string(cursor) + "."s +
                                     pretty_error(cursor, this->chars));
        };

        const auto throw_end_of_buffer_error = [&]() {
            throw std::runtime_error("JSON string node reached the end of buffer while "s +
                                     "parsing a unicode escape sequence at pos "s + std::to_string(cursor) + "."s +
                                     pretty_error(cursor, this->chars));
        };

        const auto throw_end_of_buffer_error_for_pair = [&]() {
            throw std::runtime_error("JSON string node reached the end of buffer while "s +
                                     "parsing a unicode escape sequence surrogate pair at pos "s +
                                     std::to_string(cursor) + "."s + pretty_error(cursor, this->chars));
        };

        const auto parse_utf16 = [&](std::string_view hex) -> std::uint16_t {
            std::uint16_t utf16{};
            const auto [end_ptr, error_code] = std::from_chars(hex.data(), hex.data() + hex.size(), utf16, 16);

            const bool sequence_is_valid     = (error_code == std::errc{});
            const bool sequence_parsed_fully = (end_ptr == hex.data() + hex.size());

            if (!sequence_is_valid || !sequence_parsed_fully) throw_parsing_error(hex);

            return utf16;
        };

        // | '\uxxxx\uxxxx' | '\uxxxx\uxxxx'   | '\uxxxx\uxxxx' | '\uxxxx\uxxxx'   | '\uxxxx\uxxxx'  |
        // |   ^            |    ^             |       ^        |          ^       |             ^   |
        // | start (+0)     | hex_1_start (+1) | hex_1_end (+4) | hex_2_start (+7) | hex_2_end (+10) |
        constexpr std::size_t hex_1_start     = 1;
        constexpr std::size_t hex_1_end       = 4;
        constexpr std::size_t hex_2_backslash = 5;
        constexpr std::size_t hex_2_prefix    = 6;
        constexpr std::size_t hex_2_start     = 7;
        constexpr std::size_t hex_2_end       = 10;

        const auto start = this->chars.data() + cursor;

        if (cursor + hex_1_end >= this->chars.size()) throw_end_of_buffer_error();

        const std::string_view hex_1(start + hex_1_start, 4);
        const std::uint16_t    utf16_1 = parse_utf16(hex_1);

        // Surrogate pair case
        if (0xD800 <= utf16_1 && utf16_1 <= 0xDFFF) {
            if (cursor + hex_2_end >= this->chars.size()) throw_end_of_buffer_error_for_pair();
            if (start[hex_2_backslash] != '\\') throw_surrogate_error(hex_1);
            if (start[hex_2_prefix] != 'u') throw_surrogate_error(hex_1);

            const std::string_view hex_2(start + hex_2_start, 4);
            const std::uint16_t    utf16_2 = parse_utf16(hex_2);

            const std::uint32_t codepoint = utf16_pair_to_codepoint(utf16_1, utf16_2);
            if (!codepoint_to_utf8(string_value, codepoint)) throw_parsing_error(hex_1);
            return cursor + hex_2_end;
        }
        // Regular case
        else {
            const std::uint32_t codepoint = static_cast<std::uint32_t>(utf16_1);
            if (!codepoint_to_utf8(string_value, codepoint)) throw_parsing_error(hex_1);
            return cursor + hex_1_end;
        }
    }

    void parse_string(std::string& string_value) {
        using namespace std::string_literals;

        const char* const data   = this->data;
        const std::size_t size   = this->size;
        std::size_t       cursor = this->cursor + 1; // move past the opening quote '"'

        // Serialize string while handling escape sequences.
        //
        // Doing 'string_value += c' for every char is ~50-60% slower than appending whole string at once,
        // which is why we 'buffer' appends by keeping track of 'segment_start' and 'cursor', and appending
        // whole chunks of the buffer to 'string_value' when we encounter an escape sequence or end of the string.
        //
        for (std::size_t segment_start = cursor; cursor < size; ++cursor) {
            cursor = scan_plain_json_string(data, cursor, size);
            if (cursor >= size) break;

            const char c = data[cursor];

            // Reached the end of the string
            if (c == '"') {
                if (string_value.empty()) {
                    string_value.assign(data + segment_start, cursor - segment_start);
                } else {
                    string_value.append(data + segment_start, cursor - segment_start);
                }
                this->cursor = cursor + 1; // move past the closing quote '"'
                return;
            }
            // Handle escape sequences inside the string
            else if (c == '\\') {
                ++cursor; // move past the backslash '\'

                string_value.append(data + segment_start, cursor - segment_start - 1);
                // can't buffer more than that since we have to insert special characters now

                if (cursor >= size)
                    throw std::runtime_error("JSON string node reached the end of buffer while"s +
                                             "parsing an escape sequence at pos "s + std::to_string(cursor) + "."s +
                                             pretty_error(cursor, this->chars));

                const char escaped_char = data[cursor];

                // 2-character escape sequences
                if (const char replacement_char = lookup_parsed_escaped_chars[u8(escaped_char)]) {
                    string_value += replacement_char;
                }
                // 6/12-character escape sequences (escaped unicode HEX codepoints)
                else if (escaped_char == 'u') {
                    cursor = this->parse_escaped_unicode_codepoint(cursor, string_value);
                    // moves past first 'uXXX' symbols, last symbol will be covered by the loop '++cursor',
                    // in case of paired hexes moves past the second hex too
                } else {
                    throw std::runtime_error("JSON string node encountered unexpected character {"s +
                                             std::string{escaped_char} + "} while parsing an escape sequence at pos "s +
                                             std::to_string(cursor) + "."s + pretty_error(cursor, this->chars));
                }

                // This covers all non-hex escape sequences according to ECMA-404 specification
                // [https://ecma-international.org/wp-content/uploads/ECMA-404.pdf] (page 4)

                // moving past the escaped character will be done by the loop '++cursor'
                segment_start = cursor + 1;
                continue;
            }
            // Reject unescaped control characters (codepoints U+0000 to U+001F)
            else if (u8(c) <= 31)
                throw std::runtime_error(
                    "JSON string node encountered unescaped ASCII control character character \\"s +
                    std::to_string(static_cast<int>(c)) + " at pos "s + std::to_string(cursor) + "."s +
                    pretty_error(cursor, this->chars));
        }

        throw std::runtime_error("JSON string node reached the end of buffer while parsing string contents." +
                                 pretty_error(cursor, this->chars));
    }

    Number parse_number() {
        using namespace std::string_literals;

        Number number_value;

        const auto [numer_end_ptr, error_code] =
            available_from_chars_impl(this->data + this->cursor, this->data + this->size, number_value);

        // Note:
        // std::from_chars() converts the first complete number it finds in the string,
        // for example "42 meters" would be converted to 42. We rely on that behaviour here.

        if (error_code != std::errc{}) {
            // std::errc(0) is a valid enumeration value that represents success
            // even though it does not appear in the enumerator list (which starts at 1)
            if (error_code == std::errc::invalid_argument)
                throw std::runtime_error("JSON number node could not be parsed as a number at pos "s +
                                         std::to_string(this->cursor) + "."s +
                                         pretty_error(this->cursor, this->chars));
            else if (error_code == std::errc::result_out_of_range)
                throw std::runtime_error(
                    "JSON number node parsed to number larger than its possible binary representation at pos "s +
                    std::to_string(this->cursor) + "."s + pretty_error(this->cursor, this->chars));
        }

        this->cursor = static_cast<std::size_t>(numer_end_ptr - this->data);
        return number_value;
    }

    Bool parse_true() {
        using namespace std::string_literals;
        constexpr std::size_t token_length = 4;

        if (this->cursor + token_length > this->size)
            throw std::runtime_error("JSON bool node reached the end of buffer while parsing {true}." +
                                     pretty_error(this->cursor, this->chars));

        const char* const p = this->data + this->cursor;
        const bool parsed_correctly = //
            p[0] == 't' &&            //
            p[1] == 'r' &&            //
            p[2] == 'u' &&            //
            p[3] == 'e';              //

        if (!parsed_correctly)
            throw std::runtime_error("JSON bool node could not parse {true} at pos "s +
                                     std::to_string(this->cursor) + "."s + pretty_error(this->cursor, this->chars));

        this->cursor += token_length;
        return Bool(true);
    }

    Bool parse_false() {
        using namespace std::string_literals;
        constexpr std::size_t token_length = 5;

        if (this->cursor + token_length > this->size)
            throw std::runtime_error("JSON bool node reached the end of buffer while parsing {false}." +
                                     pretty_error(this->cursor, this->chars));

        const char* const p = this->data + this->cursor;
        const bool parsed_correctly = //
            p[0] == 'f' &&            //
            p[1] == 'a' &&            //
            p[2] == 'l' &&            //
            p[3] == 's' &&            //
            p[4] == 'e';              //

        if (!parsed_correctly)
            throw std::runtime_error("JSON bool node could not parse {false} at pos "s +
                                     std::to_string(this->cursor) + "."s + pretty_error(this->cursor, this->chars));

        this->cursor += token_length;
        return Bool(false);
    }

    void parse_null() {
        using namespace std::string_literals;
        constexpr std::size_t token_length = 4;

        if (this->cursor + token_length > this->size)
            throw std::runtime_error("JSON null node reached the end of buffer while parsing {null}." +
                                     pretty_error(this->cursor, this->chars));

        const char* const p = this->data + this->cursor;
        const bool parsed_correctly = //
            p[0] == 'n' &&            //
            p[1] == 'u' &&            //
            p[2] == 'l' &&            //
            p[3] == 'l';              //

        if (!parsed_correctly)
            throw std::runtime_error("JSON null node could not parse {null} at pos "s +
                                     std::to_string(this->cursor) + "."s + pretty_error(this->cursor, this->chars));

        this->cursor += token_length;
    }
};


// ==============================
// --- JSON Serializing impl. ---
// ==============================

template <bool prettify>
inline void serialize_json_recursion(const Node& node, std::string& chars, unsigned int indent_level,
                                     bool skip_first_indent) {
    using namespace std::string_literals;
    constexpr std::size_t indent_level_size = 4;
    const std::size_t     indent_size       = indent_level_size * indent_level;

    // First indent should be skipped when printing after a key, for example:
    //    > {
    //    >     "object": {              <- first indent skipped (Object)
    //    >         "something": null    <- first indent skipped (Null)
    //    >     },
    //    >     "array": [               <- first indent skipped (Array)
    //    >          1,                  <- first indent NOT skipped (Number)
    //    >          2                   <- first indent NOT skipped (Number)
    //    >     ]
    //    > }

    // We handle 'prettify' segments through 'if constexpr'
    // to avoid any additional overhead on non-prettified serializing

    // Note:
    // The fastest way to append strings to a preallocated buffer seems to be with '+=':
    //    > chars += string_1; chars += string_2; chars += string_3;
    //
    // Using operator '+' slows things down due to additional allocations:
    //    > chars +=  string_1 + string_2 + string_3; // slow
    //
    // '.append()' performs exactly the same as '+=', but has no overload for appending single chars.
    // However, it does have an overload for appending N of some character, which is why we use if for indentation.
    //
    // 'std::ostringstream' is painfully slow compared to regular appends so it's out of the question.

    if constexpr (prettify)
        if (!skip_first_indent) chars.append(indent_size, ' ');

    // Dispatch once on Node::variant_type alternative index:
    // 0: Null, 1: Object, 2: Array, 3: String, 4: Number, 5: Bool
    switch (node.data.index()) {
        // JSON Object
        case 1: {
            const auto& object_value = *std::get_if<Object>(&node.data);

            // Skip all logic for empty objects
            if (object_value.empty()) {
                chars.append("{}", 2);
                return;
            }

            if constexpr (prettify) chars.append("{\n", 2);
            else chars.push_back('{');

            for (auto it = object_value.cbegin();;) {
                if constexpr (prettify) chars.append(indent_size + indent_level_size, ' ');
                // Key
                chars.push_back('"');
                chars.append(it->first);
                if constexpr (prettify) chars.append("\": ", 3);
                else chars.append("\":", 2);
                // Value
                serialize_json_recursion<prettify>(it->second, chars, indent_level + 1, true);
                // Comma
                if (++it != object_value.cend()) { // prevents trailing comma
                    if constexpr (prettify) chars.append(",\n", 2);
                    else chars.push_back(',');
                } else {
                    if constexpr (prettify) chars.push_back('\n');
                    break;
                }
            }

            if constexpr (prettify) chars.append(indent_size, ' ');
            chars.push_back('}');
            return;
        }
        // JSON Array
        case 2: {
            const auto& array_value = *std::get_if<Array>(&node.data);

            // Skip all logic for empty arrays
            if (array_value.empty()) {
                chars.append("[]", 2);
                return;
            }

            if constexpr (prettify) chars.append("[\n", 2);
            else chars.push_back('[');

            for (auto it = array_value.cbegin();;) {
                // Node
                serialize_json_recursion<prettify>(*it, chars, indent_level + 1);
                // Comma
                if (++it != array_value.cend()) { // prevents trailing comma
                    if constexpr (prettify) chars.append(",\n", 2);
                    else chars.push_back(',');
                } else {
                    if constexpr (prettify) chars.push_back('\n');
                    break;
                }
            }
            if constexpr (prettify) chars.append(indent_size, ' ');
            chars.push_back(']');
            return;
        }
        // String
        case 3: {
            const auto&       string_value = *std::get_if<String>(&node.data);
            const char* const str_data     = string_value.data();
            const std::size_t str_size     = string_value.size();

            chars.push_back('"');

            // Serialize string while handling escape sequences.
            // Plain runs are skipped with 'scan_plain_json_string()' and appended in chunks.
            std::size_t segment_start = 0;
            for (std::size_t i = 0; i < str_size; ++i) {
                i = scan_plain_json_string(str_data, i, str_size);
                if (i >= str_size) break;
                if (const char escaped_char_replacement = lookup_serialized_escaped_chars[u8(str_data[i])]) {
                    chars.append(str_data + segment_start, i - segment_start);
                    const char esc[2] = {'\\', escaped_char_replacement};
                    chars.append(esc, 2);
                    segment_start = i + 1; // skip over the "actual" technical character in the string
                }
            }
            chars.append(str_data + segment_start, str_size - segment_start);

            chars.push_back('"');
            return;
        }
        // Number
        case 4: {
            const auto number_value = *std::get_if<Number>(&node.data);

            constexpr int max_exponent = std::numeric_limits<Number>::max_exponent10;
            constexpr int max_digits =
                4 + std::numeric_limits<Number>::max_digits10 + std::max(2, log10_ceil(max_exponent));
            // should be the smallest buffer size to account for all possible 'std::to_chars()' outputs,
            // see [https://stackoverflow.com/questions/68472720/stdto-chars-minimal-floating-point-buffer-size]

            std::array<char, max_digits> buffer;

            const auto [number_end_ptr, error_code] =
                std::to_chars(buffer.data(), buffer.data() + buffer.size(), number_value);

            if (error_code != std::errc{})
                throw std::runtime_error(
                    "JSON serializing encountered std::to_chars() formatting error while serializing value {"s +
                    std::to_string(number_value) + "}."s);

            // Save NaN/Inf cases as strings, since JSON spec doesn't include IEEE 754.
            // (!) May result in non-homogenous arrays like [ 1.0, "inf" , 3.0, 4.0, "nan" ]
            if (std::isfinite(number_value)) {
                chars.append(buffer.data(), static_cast<std::size_t>(number_end_ptr - buffer.data()));
            } else {
                chars.push_back('"');
                chars.append(buffer.data(), static_cast<std::size_t>(number_end_ptr - buffer.data()));
                chars.push_back('"');
            }
            return;
        }
        // Bool
        case 5: {
            const auto bool_value = *std::get_if<Bool>(&node.data);
            if (bool_value) chars.append("true", 4);
            else chars.append("false", 5);
            return;
        }
        // Null
        case 0:
        default: chars.append("null", 4); return;
    }
}

inline void serialize_json_to_buffer(std::string& chars, const Node& node, Format format) {
    if (format == Format::PRETTY) serialize_json_recursion<true>(node, chars);
    else serialize_json_recursion<false>(node, chars);
}

// ========================
// --- JSON parsing API ---
// ========================

[[nodiscard]] inline Node from_string(const std::string& chars,
                                      unsigned int       recursion_limit = default_recursion_limit) {
    Parser parser(chars, recursion_limit);
    parser.skip_nonsignificant_whitespace(); // skip leading whitespace
    Node node;
    parser.parse_node(node); // starts parsing recursively from the root node

    // Check for invalid trailing symbols
    using namespace std::string_literals;

    for (auto cursor = parser.cursor; cursor < chars.size(); ++cursor)
        if (!lookup_whitespace_chars[u8(chars[cursor])])
            throw std::runtime_error("Invalid trailing symbols encountered after the root JSON node at pos "s +
                                     std::to_string(cursor) + "."s + pretty_error(cursor, chars));

    return node;
}
[[nodiscard]] inline Node from_file(const std::string& filepath,
                                    unsigned int       recursion_limit = default_recursion_limit) {
    const std::string chars = read_file_to_string(filepath);
    return from_string(chars, recursion_limit);
}

namespace literals {
[[nodiscard]] inline Node operator""_utl_json(const char* c_str, std::size_t c_str_size) {
    return from_string(std::string(c_str, c_str_size));
}
} // namespace literals

// ============================
// --- Structure reflection ---
// ============================

// --- from-struct utils ---
// -------------------------

template <class T>
constexpr bool is_reflected_struct = false;
// this trait allows us to "mark" all reflected struct types, we use it to handle nested classes
// and call 'to_struct()' / 'from_struct()' recursively whenever necessary

template <class T>
[[nodiscard]] utl::json::impl::Node from_struct(const T&) {
    static_assert(always_false_v<T>,
                  "Provided type doesn't have a defined JSON reflection. Use 'UTL_JSON_REFLECT' macro to define one.");
    // compile-time protection against calling 'from_struct()' on types that don't have reflection,
    // we can also provide a proper error message here
    return {};
    // this is needed to silence "no return in a function" warning that appears even if this specialization
    // (which by itself should cause a compile error) doesn't get compiled
}

template <class T>
void assign_value_to_node(Node& node, const T& value) {
    if constexpr (is_json_convertible_v<T>) node = value;
    // it is critical that the trait above performs DEEP check for JSON convertibility and not a shallow one,
    // we want to detect things like 'std::vector<int>' as convertible, but not things like 'std::vector<MyStruct>',
    // these should expand over their element type / mapped type further until either they either reach
    // the reflected 'MyStruct' or end up on a dead end, which means an impossible conversion
    else if constexpr (is_reflected_struct<T>) node = from_struct(value);
    else if constexpr (is_object_like_v<T>) {
        node = Object{};
        for (const auto& [key, val] : value) {
            Node single_node;
            assign_value_to_node(single_node, val);
            node.get_object().emplace(key, std::move(single_node));
        }
    } else if constexpr (is_array_like_v<T>) {
        node = Array{};
        for (const auto& elem : value) {
            Node single_node;
            assign_value_to_node(single_node, elem);
            node.get_array().emplace_back(std::move(single_node));
        }
    } else static_assert(always_false_v<T>, "Could not resolve recursive conversion from 'T' to 'json::Node'.");
}

#define utl_json_from_struct_assign(fieldname_) assign_value_to_node(json[#fieldname_], val.fieldname_);

// --- to-struct utils ---
// -----------------------

// Assigning JSON node to a value for arbitrary type is a bit of an "incorrect" problem,
// since we can't possibly know the API of the type we're assigning stuff to.
// Object-like and array-like types need special handling that expands their nodes recursively,
// we can't directly assign 'std::vector<Node>' to 'std::vector<double>' like we would with simpler types.
template <class T>
void assign_node_to_value_recursively(T& value, const Node& node) {
    if constexpr (is_string_like_v<T>) value = node.get_string();
    else if constexpr (is_object_like_v<T>) {
        const auto object = node.get_object();
        for (const auto& [key, val] : object) assign_node_to_value_recursively(value[key], val);
    } else if constexpr (is_array_like_v<T>) {
        const auto array = node.get_array();
        value.resize(array.size());
        for (std::size_t i = 0; i < array.size(); ++i) assign_node_to_value_recursively(value[i], array[i]);
    } else if constexpr (is_bool_like_v<T>) value = node.get_bool();
    else if constexpr (is_null_like_v<T>) value = node.get_null();
    else if constexpr (is_numeric_like_v<T>) value = static_cast<T>(node.get_number());
    else if constexpr (is_reflected_struct<T>) value = node.to_struct<T>();
    else static_assert(always_false_v<T>, "Method is a non-exhaustive visitor of std::variant<>.");
}

// Not sure how to generically handle array-like types with compile-time known size,
// so we're just going to make a special case for 'std::array'
template <class T, std::size_t N>
void assign_node_to_value_recursively(std::array<T, N>& value, const Node& node) {
    using namespace std::string_literals;

    const auto array = node.get_array();

    if (array.size() != value.size())
        throw std::runtime_error("JSON to structure serializer encountered non-mathing std::array size of "s +
                                 std::to_string(value.size()) + ", corresponding node has a size of "s +
                                 std::to_string(array.size()) + "."s);

    for (std::size_t i = 0; i < array.size(); ++i) assign_node_to_value_recursively(value[i], array[i]);
}

#define utl_json_to_struct_assign(fieldname_)                                                                          \
    if (this->contains(#fieldname_)) assign_node_to_value_recursively(val.fieldname_, this->at(#fieldname_));
// JSON might not have an entry corresponding to each structure member,
// such members will stay defaulted according to the struct constructor

// --- Codegen ---
// ---------------

#define UTL_JSON_REFLECT(struct_name_, ...)                                                                            \
                                                                                                                       \
    template <>                                                                                                        \
    constexpr bool utl::json::impl::is_reflected_struct<struct_name_> = true;                                          \
                                                                                                                       \
    template <>                                                                                                        \
    inline utl::json::impl::Node utl::json::impl::from_struct<struct_name_>(const struct_name_& val) {                 \
        utl::json::impl::Node json;                                                                                    \
        /* map 'json["<FIELDNAME>"] = val.<FIELDNAME>;' */                                                             \
        utl_json_map(utl_json_from_struct_assign, __VA_ARGS__);                                                        \
        return json;                                                                                                   \
    }                                                                                                                  \
                                                                                                                       \
    template <>                                                                                                        \
    inline auto utl::json::impl::Node::to_struct<struct_name_>() const -> struct_name_ {                               \
        struct_name_ val;                                                                                              \
        /* map 'val.<FIELDNAME> = this->at("<FIELDNAME>").get<decltype(val.<FIELDNAME>)>();' */                        \
        utl_json_map(utl_json_to_struct_assign, __VA_ARGS__);                                                          \
        return val;                                                                                                    \
    }                                                                                                                  \
                                                                                                                       \
    static_assert(true)


} // namespace utl::json::impl

// ______________________ PUBLIC API ______________________

namespace utl::json {

using impl::Format;

using impl::Node;

using impl::Object;
using impl::Array;
using impl::String;
using impl::Number;
using impl::Bool;
using impl::Null;

using impl::from_string;
using impl::from_file;
using impl::from_struct;

namespace literals = impl::literals;

// macro -> UTL_JSON_REFLECT

using impl::is_reflected_struct;

} // namespace utl::json

#endif
#endif // module utl::json