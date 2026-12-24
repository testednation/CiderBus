/**
 * @file plist.cpp
 * @brief Clean-room Apple XML Plist & Binary Plist (bplist00) parser and serializer.
 */

#include "plist.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace idevice {

/* ========================================================================= */
/* Base64 Codec                                                              */
/* ========================================================================= */

std::string base64_encode(std::span<const uint8_t> data) {
    static constexpr char kTbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < data.size()) {
        uint32_t n = (static_cast<uint32_t>(data[i]) << 16) |
                     (static_cast<uint32_t>(data[i + 1]) << 8) |
                     static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(n >> 18) & 63]);
        out.push_back(kTbl[(n >> 12) & 63]);
        out.push_back(kTbl[(n >> 6) & 63]);
        out.push_back(kTbl[n & 63]);
        i += 3;
    }
    if (i < data.size()) {
        uint32_t n = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < data.size()) n |= static_cast<uint32_t>(data[i + 1]) << 8;
        out.push_back(kTbl[(n >> 18) & 63]);
        out.push_back(kTbl[(n >> 12) & 63]);
        out.push_back((i + 1 < data.size()) ? kTbl[(n >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

std::vector<uint8_t> base64_decode(std::string_view encoded) {
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<uint8_t> out;
    uint32_t acc = 0;
    int bits = 0;
    for (char ch : encoded) {
        if (ch == '=') break;
        int v = val(static_cast<unsigned char>(ch));
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

std::string PlistValue::to_display_string() const {
    if (auto* s = as_string()) return *s;
    if (auto i = as_int()) return std::to_string(*i);
    if (auto b = as_bool()) return *b ? "true" : "false";
    if (auto* r = std::get_if<double>(&value)) {
        std::ostringstream os;
        os << *r;
        return os.str();
    }
    if (auto* d = as_data()) return base64_encode(*d);
    return {};
}

/* ========================================================================= */
/* Recursive Apple XML Plist Parser & Serializer                             */
/* ========================================================================= */

namespace {

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&':  out += "&amp;"; break;
        case '<':  out += "&lt;"; break;
        case '>':  out += "&gt;"; break;
        case '"':  out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

std::string xml_unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            if (s.substr(i, 5) == "&amp;")       { out.push_back('&');  i += 4; continue; }
            if (s.substr(i, 4) == "&lt;")        { out.push_back('<');  i += 3; continue; }
            if (s.substr(i, 4) == "&gt;")        { out.push_back('>');  i += 3; continue; }
            if (s.substr(i, 6) == "&quot;")      { out.push_back('"');  i += 5; continue; }
            if (s.substr(i, 6) == "&apos;")      { out.push_back('\''); i += 5; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

class XmlParser {
public:
    explicit XmlParser(std::string_view src) : src_(src) {}

    std::optional<PlistValue> parse_root() {
        while (pos_ < src_.size()) {
            skip_ws();
            if (starts_with("<?") || starts_with("<!")) {
                skip_decl();
                continue;
            }
            if (starts_with("<plist")) {
                skip_tag_open();
                skip_ws();
                auto val = parse_node(0);
                return val;
            }
            break;
        }
        return std::nullopt;
    }

private:
    bool starts_with(std::string_view prefix) const {
        return src_.substr(pos_, prefix.size()) == prefix;
    }

    void skip_ws() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    void skip_decl() {
        if (starts_with("<!--")) {
            size_t end = src_.find("-->", pos_ + 4);
            pos_ = (end == std::string_view::npos) ? src_.size() : (end + 3);
            return;
        }
        size_t end = src_.find('>', pos_);
        pos_ = (end == std::string_view::npos) ? src_.size() : (end + 1);
    }

    void skip_tag_open() {
        size_t end = src_.find('>', pos_);
        pos_ = (end == std::string_view::npos) ? src_.size() : (end + 1);
    }

    struct Tag {
        std::string name;
        bool closing = false;
        bool self_closing = false;
    };

    std::optional<Tag> read_tag() {
        skip_ws();
        while (starts_with("<!--")) {
            skip_decl();
            skip_ws();
        }
        if (pos_ >= src_.size() || src_[pos_] != '<') return std::nullopt;
        size_t gt = src_.find('>', pos_ + 1);
        if (gt == std::string_view::npos) return std::nullopt;

        std::string_view inner = src_.substr(pos_ + 1, gt - pos_ - 1);
        pos_ = gt + 1;

        Tag t;
        if (!inner.empty() && inner.front() == '/') {
            t.closing = true;
            inner.remove_prefix(1);
        }
        if (!inner.empty() && inner.back() == '/') {
            t.self_closing = true;
            inner.remove_suffix(1);
        }
        size_t sp = 0;
        while (sp < inner.size() && !std::isspace(static_cast<unsigned char>(inner[sp]))) ++sp;
        t.name = std::string(inner.substr(0, sp));
        return t;
    }

    std::optional<std::string> read_text_until_close(const std::string& tag_name) {
        std::string close_tok = "</" + tag_name + ">";
        size_t close_pos = src_.find(close_tok, pos_);
        if (close_pos == std::string_view::npos) return std::nullopt;
        std::string text = xml_unescape(src_.substr(pos_, close_pos - pos_));
        pos_ = close_pos + close_tok.size();
        return text;
    }

    std::optional<PlistValue> parse_node(int depth) {
        if (depth > 64) return std::nullopt;
        auto tag = read_tag();
        if (!tag || tag->closing) return std::nullopt;

        if (tag->name == "true")  return PlistValue(true);
        if (tag->name == "false") return PlistValue(false);

        if (tag->name == "string" || tag->name == "date") {
            if (tag->self_closing) return PlistValue(std::string{});
            auto txt = read_text_until_close(tag->name);
            if (!txt) return std::nullopt;
            return PlistValue(std::move(*txt));
        }

        if (tag->name == "integer") {
            if (tag->self_closing) return PlistValue(int64_t{0});
            auto txt = read_text_until_close("integer");
            if (!txt) return std::nullopt;
            try {
                return PlistValue(static_cast<int64_t>(std::stoll(*txt)));
            } catch (...) {
                return std::nullopt;
            }
        }

        if (tag->name == "real") {
            if (tag->self_closing) return PlistValue(0.0);
            auto txt = read_text_until_close("real");
            if (!txt) return std::nullopt;
            try {
                return PlistValue(std::stod(*txt));
            } catch (...) {
                return std::nullopt;
            }
        }

        if (tag->name == "data") {
            if (tag->self_closing) return PlistValue(PlistData{});
            auto txt = read_text_until_close("data");
            if (!txt) return std::nullopt;
            return PlistValue(base64_decode(*txt));
        }

        if (tag->name == "array") {
            PlistArray arr;
            if (tag->self_closing) return PlistValue(std::move(arr));
            while (pos_ < src_.size()) {
                skip_ws();
                if (starts_with("</array>")) {
                    pos_ += 8;
                    return PlistValue(std::move(arr));
                }
                auto elem = parse_node(depth + 1);
                if (!elem) return std::nullopt;
                arr.push_back(std::move(*elem));
            }
            return std::nullopt;
        }

        if (tag->name == "dict") {
            PlistDict dict;
            if (tag->self_closing) return PlistValue(std::move(dict));
            while (pos_ < src_.size()) {
                skip_ws();
                if (starts_with("</dict>")) {
                    pos_ += 7;
                    return PlistValue(std::move(dict));
                }
                auto key_tag = read_tag();
                if (!key_tag || key_tag->closing || key_tag->name != "key") return std::nullopt;
                std::string key;
                if (!key_tag->self_closing) {
                    auto k = read_text_until_close("key");
                    if (!k) return std::nullopt;
                    key = std::move(*k);
                }
                auto val = parse_node(depth + 1);
                if (!val) return std::nullopt;
                dict[std::move(key)] = std::move(*val);
            }
            return std::nullopt;
        }

        return std::nullopt;
    }

    std::string_view src_;
    size_t pos_ = 0;
};

void write_xml_node(std::ostringstream& os, const PlistValue& v) {
    if (v.is_bool()) {
        os << (*v.as_bool() ? "<true/>" : "<false/>");
    } else if (v.is_int()) {
        os << "<integer>" << *v.as_int() << "</integer>";
    } else if (v.is_real()) {
        os << "<real>" << std::setprecision(17) << std::get<double>(v.value) << "</real>";
    } else if (v.is_string()) {
        os << "<string>" << xml_escape(*v.as_string()) << "</string>";
    } else if (v.is_data()) {
        os << "<data>" << base64_encode(*v.as_data()) << "</data>";
    } else if (v.is_array()) {
        os << "<array>";
        for (const auto& elem : *v.as_array()) {
            write_xml_node(os, elem);
        }
        os << "</array>";
    } else if (v.is_dict()) {
        os << "<dict>";
        for (const auto& [k, val] : *v.as_dict()) {
            os << "<key>" << xml_escape(k) << "</key>";
            write_xml_node(os, val);
        }
        os << "</dict>";
    } else {
        os << "<string></string>";
    }
}

/* ========================================================================= */
/* Apple Binary Plist (bplist00) Parser & Serializer                         */
/* ========================================================================= */

uint64_t read_be_uint(const uint8_t* p, size_t nbytes) {
    uint64_t v = 0;
    for (size_t i = 0; i < nbytes; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

void append_be_uint(std::vector<uint8_t>& out, uint64_t v, size_t nbytes) {
    for (size_t i = nbytes; i > 0; --i) {
        out.push_back(static_cast<uint8_t>((v >> ((i - 1) * 8)) & 0xFFu));
    }
}

class BplistParser {
public:
    explicit BplistParser(std::span<const uint8_t> data) : data_(data) {}

    std::optional<PlistValue> parse() {
        if (data_.size() < 40) return std::nullopt;
        if (std::memcmp(data_.data(), "bplist00", 8) != 0) return std::nullopt;

        const uint8_t* tr = data_.data() + (data_.size() - 32);
        offset_size_ = tr[6];
        ref_size_    = tr[7];
        num_objects_ = read_be_uint(tr + 8, 8);
        top_object_  = read_be_uint(tr + 16, 8);
        offset_tbl_  = read_be_uint(tr + 24, 8);

        if (offset_size_ == 0 || offset_size_ > 8 || ref_size_ == 0 || ref_size_ > 8) return std::nullopt;
        if (num_objects_ == 0 || top_object_ >= num_objects_) return std::nullopt;
        if (offset_tbl_ >= data_.size() - 32) return std::nullopt;
        if (num_objects_ > (data_.size() - 32 - offset_tbl_) / offset_size_) return std::nullopt;

        return parse_object(top_object_, 0);
    }

private:
    std::optional<size_t> read_length(uint8_t low_nibble, size_t& cursor) {
        if (low_nibble != 0x0Fu) return static_cast<size_t>(low_nibble);
        if (cursor >= data_.size()) return std::nullopt;
        uint8_t int_marker = data_[cursor++];
        if ((int_marker & 0xF0u) != 0x10u) return std::nullopt;
        size_t nbytes = size_t{1} << (int_marker & 0x0Fu);
        if (nbytes > 8 || cursor + nbytes > data_.size()) return std::nullopt;
        uint64_t len = read_be_uint(data_.data() + cursor, nbytes);
        cursor += nbytes;
        return static_cast<size_t>(len);
    }

    std::optional<PlistValue> parse_object(uint64_t obj_idx, int depth) {
        if (depth > 64 || obj_idx >= num_objects_) return std::nullopt;
        size_t off = static_cast<size_t>(
            read_be_uint(data_.data() + offset_tbl_ + obj_idx * offset_size_, offset_size_));
        if (off >= offset_tbl_) return std::nullopt;

        uint8_t marker = data_[off++];
        uint8_t hi = (marker & 0xF0u) >> 4;
        uint8_t lo = marker & 0x0Fu;

        switch (hi) {
        case 0x0:
            if (lo == 0x8) return PlistValue(false);
            if (lo == 0x9) return PlistValue(true);
            return PlistValue();
        case 0x1: {
            size_t nbytes = size_t{1} << lo;
            if (nbytes > 8 || off + nbytes > offset_tbl_) return std::nullopt;
            uint64_t raw = read_be_uint(data_.data() + off, nbytes);
            return PlistValue(static_cast<int64_t>(raw));
        }
        case 0x2: {
            size_t nbytes = size_t{1} << lo;
            if (off + nbytes > offset_tbl_) return std::nullopt;
            if (nbytes == 4) {
                uint32_t bits = static_cast<uint32_t>(read_be_uint(data_.data() + off, 4));
                float f = 0.0f;
                std::memcpy(&f, &bits, 4);
                return PlistValue(static_cast<double>(f));
            }
            if (nbytes == 8) {
                uint64_t bits = read_be_uint(data_.data() + off, 8);
                double d = 0.0;
                std::memcpy(&d, &bits, 8);
                return PlistValue(d);
            }
            return std::nullopt;
        }
        case 0x4: {
            auto len = read_length(lo, off);
            if (!len || off + *len > offset_tbl_) return std::nullopt;
            return PlistValue(PlistData(data_.begin() + static_cast<ptrdiff_t>(off),
                                        data_.begin() + static_cast<ptrdiff_t>(off + *len)));
        }
        case 0x5: {
            auto len = read_length(lo, off);
            if (!len || off + *len > offset_tbl_) return std::nullopt;
            return PlistValue(std::string(reinterpret_cast<const char*>(data_.data() + off), *len));
        }
        case 0x6: {
            auto chars = read_length(lo, off);
            if (!chars || off + (*chars * 2) > offset_tbl_) return std::nullopt;
            std::string utf8;
            for (size_t i = 0; i < *chars; ++i) {
                uint16_t ch = static_cast<uint16_t>((data_[off + i * 2] << 8) | data_[off + i * 2 + 1]);
                if (ch < 0x80) {
                    utf8.push_back(static_cast<char>(ch));
                } else if (ch < 0x800) {
                    utf8.push_back(static_cast<char>(0xC0 | (ch >> 6)));
                    utf8.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
                } else {
                    utf8.push_back(static_cast<char>(0xE0 | (ch >> 12)));
                    utf8.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
                    utf8.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
                }
            }
            return PlistValue(std::move(utf8));
        }
        case 0xA: {
            auto count = read_length(lo, off);
            if (!count || off + (*count * ref_size_) > offset_tbl_) return std::nullopt;
            PlistArray arr;
            arr.reserve(*count);
            for (size_t i = 0; i < *count; ++i) {
                uint64_t ref = read_be_uint(data_.data() + off + i * ref_size_, ref_size_);
                auto elem = parse_object(ref, depth + 1);
                if (!elem) return std::nullopt;
                arr.push_back(std::move(*elem));
            }
            return PlistValue(std::move(arr));
        }
        case 0xD: {
            auto count = read_length(lo, off);
            if (!count || off + (*count * 2 * ref_size_) > offset_tbl_) return std::nullopt;
            PlistDict dict;
            for (size_t i = 0; i < *count; ++i) {
                uint64_t kref = read_be_uint(data_.data() + off + i * ref_size_, ref_size_);
                uint64_t vref = read_be_uint(data_.data() + off + (*count + i) * ref_size_, ref_size_);
                auto kval = parse_object(kref, depth + 1);
                auto vval = parse_object(vref, depth + 1);
                if (!kval || !kval->is_string() || !vval) return std::nullopt;
                dict[*kval->as_string()] = std::move(*vval);
            }
            return PlistValue(std::move(dict));
        }
        default:
            return std::nullopt;
        }
    }

    std::span<const uint8_t> data_;
    size_t offset_size_ = 0;
    size_t ref_size_    = 0;
    uint64_t num_objects_ = 0;
    uint64_t top_object_  = 0;
    uint64_t offset_tbl_  = 0;
};

struct BplistEncoder {
    std::vector<const PlistValue*> objects;
    std::vector<PlistValue> temp_keys;

    size_t collect(const PlistValue& v) {
        size_t idx = objects.size();
        objects.push_back(&v);
        if (auto* arr = v.as_array()) {
            for (const auto& e : *arr) collect(e);
        } else if (auto* d = v.as_dict()) {
            for (const auto& [k, val] : *d) {
                temp_keys.emplace_back(k);
            }
            (void)d;
        }
        return idx;
    }
};

void write_bplist_header_len(std::vector<uint8_t>& out, uint8_t hi_nibble, size_t len) {
    if (len < 15) {
        out.push_back(static_cast<uint8_t>((hi_nibble << 4) | (len & 0x0Fu)));
    } else {
        out.push_back(static_cast<uint8_t>((hi_nibble << 4) | 0x0Fu));
        if (len <= 0xFFu) {
            out.push_back(0x10u);
            out.push_back(static_cast<uint8_t>(len));
        } else if (len <= 0xFFFFu) {
            out.push_back(0x11u);
            append_be_uint(out, len, 2);
        } else {
            out.push_back(0x12u);
            append_be_uint(out, len, 4);
        }
    }
}

} // namespace

std::optional<PlistValue> plist_parse_xml(std::string_view xml) {
    XmlParser p(xml);
    return p.parse_root();
}

std::optional<PlistValue> plist_parse_binary(std::span<const uint8_t> bytes) {
    BplistParser p(bytes);
    return p.parse();
}

std::optional<PlistValue> plist_parse(std::span<const uint8_t> bytes) {
    if (bytes.size() >= 8 && std::memcmp(bytes.data(), "bplist00", 8) == 0) {
        return plist_parse_binary(bytes);
    }
    return plist_parse_xml(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

std::string plist_to_xml(const PlistValue& root) {
    std::ostringstream os;
    os << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
       << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
          "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
       << "<plist version=\"1.0\">";
    write_xml_node(os, root);
    os << "</plist>";
    return os.str();
}

std::vector<uint8_t> plist_to_binary(const PlistValue& root) {
    /* Flatten all nodes (owned copies) in pre-order for simple deterministic indexing */
    struct FlatNode {
        const PlistValue* ptr = nullptr;
        std::string owned_key;
        bool is_key = false;
        std::vector<uint32_t> child_refs;
    };

    std::vector<FlatNode> nodes;
    auto add_node = [&](auto&& self, const PlistValue& v) -> uint32_t {
        uint32_t id = static_cast<uint32_t>(nodes.size());
        nodes.push_back(FlatNode{&v, {}, false, {}});
        if (auto* arr = v.as_array()) {
            std::vector<uint32_t> refs;
            refs.reserve(arr->size());
            for (const auto& elem : *arr) refs.push_back(self(self, elem));
            nodes[id].child_refs = std::move(refs);
        } else if (auto* dict = v.as_dict()) {
            std::vector<uint32_t> krefs, vrefs;
            krefs.reserve(dict->size());
            vrefs.reserve(dict->size());
            for (const auto& [k, val] : *dict) {
                uint32_t kid = static_cast<uint32_t>(nodes.size());
                nodes.push_back(FlatNode{nullptr, k, true, {}});
                krefs.push_back(kid);
                vrefs.push_back(self(self, val));
            }
            nodes[id].child_refs = std::move(krefs);
            nodes[id].child_refs.insert(nodes[id].child_refs.end(), vrefs.begin(), vrefs.end());
        }
        return id;
    };

    add_node(add_node, root);

    const size_t ref_size = (nodes.size() <= 0xFFu) ? 1 : ((nodes.size() <= 0xFFFFu) ? 2 : 4);
    std::vector<uint8_t> out = {'b', 'p', 'l', 'i', 's', 't', '0', '0'};
    std::vector<uint64_t> offsets(nodes.size(), 0);

    for (size_t i = 0; i < nodes.size(); ++i) {
        offsets[i] = out.size();
        const auto& n = nodes[i];
        if (n.is_key) {
            write_bplist_header_len(out, 0x5, n.owned_key.size());
            out.insert(out.end(), n.owned_key.begin(), n.owned_key.end());
            continue;
        }
        const PlistValue& v = *n.ptr;
        if (v.is_null()) {
            out.push_back(0x00u);
        } else if (v.is_bool()) {
            out.push_back(*v.as_bool() ? 0x09u : 0x08u);
        } else if (v.is_int()) {
            int64_t iv = *v.as_int();
            if (iv >= 0 && iv <= 0xFF) {
                out.push_back(0x10u);
                out.push_back(static_cast<uint8_t>(iv));
            } else if (iv >= 0 && iv <= 0xFFFF) {
                out.push_back(0x11u);
                append_be_uint(out, static_cast<uint64_t>(iv), 2);
            } else if (iv >= 0 && iv <= 0xFFFFFFFFLL) {
                out.push_back(0x12u);
                append_be_uint(out, static_cast<uint64_t>(iv), 4);
            } else {
                out.push_back(0x13u);
                append_be_uint(out, static_cast<uint64_t>(iv), 8);
            }
        } else if (v.is_real()) {
            double dv = std::get<double>(v.value);
            uint64_t bits = 0;
            std::memcpy(&bits, &dv, 8);
            out.push_back(0x23u);
            append_be_uint(out, bits, 8);
        } else if (v.is_data()) {
            const auto& d = *v.as_data();
            write_bplist_header_len(out, 0x4, d.size());
            out.insert(out.end(), d.begin(), d.end());
        } else if (v.is_string()) {
            const auto& s = *v.as_string();
            write_bplist_header_len(out, 0x5, s.size());
            out.insert(out.end(), s.begin(), s.end());
        } else if (v.is_array()) {
            write_bplist_header_len(out, 0xA, n.child_refs.size());
            for (uint32_t r : n.child_refs) append_be_uint(out, r, ref_size);
        } else if (v.is_dict()) {
            write_bplist_header_len(out, 0xD, n.child_refs.size() / 2);
            for (uint32_t r : n.child_refs) append_be_uint(out, r, ref_size);
        }
    }

    const uint64_t offset_tbl_pos = out.size();
    const size_t offset_size = (offset_tbl_pos <= 0xFFu) ? 1 : ((offset_tbl_pos <= 0xFFFFu) ? 2 : 4);
    for (uint64_t off : offsets) {
        append_be_uint(out, off, offset_size);
    }

    /* 32-byte bplist00 trailer */
    for (int i = 0; i < 6; ++i) out.push_back(0);
    out.push_back(static_cast<uint8_t>(offset_size));
    out.push_back(static_cast<uint8_t>(ref_size));
    append_be_uint(out, nodes.size(), 8);
    append_be_uint(out, 0, 8); /* top object index */
    append_be_uint(out, offset_tbl_pos, 8);
    return out;
}

} // namespace idevice
