/**
 * @file plist.hpp
 * @brief Clean-room Apple XML Plist & Binary Plist (bplist00) DOM, parser, and serializer.
 */

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace idevice {

struct PlistValue;
using PlistArray = std::vector<PlistValue>;
using PlistDict  = std::map<std::string, PlistValue>;
using PlistData  = std::vector<uint8_t>;

struct PlistValue {
    using Storage = std::variant<
        std::monostate,
        bool,
        int64_t,
        double,
        std::string,
        PlistData,
        PlistArray,
        PlistDict>;

    Storage value;

    PlistValue() = default;
    PlistValue(bool b) : value(b) {}
    PlistValue(int64_t i) : value(i) {}
    PlistValue(int i) : value(static_cast<int64_t>(i)) {}
    PlistValue(uint32_t u) : value(static_cast<int64_t>(u)) {}
    PlistValue(double d) : value(d) {}
    PlistValue(std::string s) : value(std::move(s)) {}
    PlistValue(const char* s) : value(std::string(s ? s : "")) {}
    PlistValue(PlistData d) : value(std::move(d)) {}
    PlistValue(PlistArray a) : value(std::move(a)) {}
    PlistValue(PlistDict m) : value(std::move(m)) {}

    bool is_null()   const noexcept { return std::holds_alternative<std::monostate>(value); }
    bool is_bool()   const noexcept { return std::holds_alternative<bool>(value); }
    bool is_int()    const noexcept { return std::holds_alternative<int64_t>(value); }
    bool is_real()   const noexcept { return std::holds_alternative<double>(value); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(value); }
    bool is_data()   const noexcept { return std::holds_alternative<PlistData>(value); }
    bool is_array()  const noexcept { return std::holds_alternative<PlistArray>(value); }
    bool is_dict()   const noexcept { return std::holds_alternative<PlistDict>(value); }

    const PlistDict*  as_dict()   const noexcept { return std::get_if<PlistDict>(&value); }
    PlistDict*        as_dict()         noexcept { return std::get_if<PlistDict>(&value); }
    const PlistArray* as_array()  const noexcept { return std::get_if<PlistArray>(&value); }
    const std::string* as_string() const noexcept { return std::get_if<std::string>(&value); }
    const PlistData*  as_data()   const noexcept { return std::get_if<PlistData>(&value); }
    std::optional<int64_t> as_int() const noexcept {
        if (auto* p = std::get_if<int64_t>(&value)) return *p;
        return std::nullopt;
    }
    std::optional<bool> as_bool() const noexcept {
        if (auto* p = std::get_if<bool>(&value)) return *p;
        return std::nullopt;
    }

    const PlistValue* find(std::string_view key) const {
        auto* d = as_dict();
        if (!d) return nullptr;
        auto it = d->find(std::string(key));
        return (it != d->end()) ? &it->second : nullptr;
    }

    /** Formats scalar values cleanly as string for display/CLI convenience. */
    std::string to_display_string() const;
};

/** Parses either XML plist or binary plist (bplist00) automatically. */
std::optional<PlistValue> plist_parse(std::span<const uint8_t> bytes);
std::optional<PlistValue> plist_parse_xml(std::string_view xml);
std::optional<PlistValue> plist_parse_binary(std::span<const uint8_t> bytes);

/** Serializes a PlistValue to canonical Apple XML plist 1.0. */
std::string plist_to_xml(const PlistValue& root);

/** Serializes a PlistValue to canonical Apple Binary Plist (bplist00). */
std::vector<uint8_t> plist_to_binary(const PlistValue& root);

std::string base64_encode(std::span<const uint8_t> data);
std::vector<uint8_t> base64_decode(std::string_view encoded);

} // namespace idevice
