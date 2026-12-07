// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/write/serialize.hh>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ypdf::write {

namespace {

// Map a Unicode code point to PDFDocEncoding (ISO 32000-1 Annex D Table D.2),
// or -1 if not representable in PDFDocEncoding.
int unicode_to_pdfdoc(uint32_t cp)
{
    if (cp < 0x80)
        return int(cp);
    if (cp >= 0xa1 && cp <= 0xff && cp != 0xad)
        return int(cp);

    static constexpr uint16_t kHigh[33] = {
        0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044,
        0x2039, 0x203a, 0x2212, 0x2030, 0x201e, 0x201c, 0x201d, 0x2018,
        0x2019, 0x201a, 0x2122, 0xfb01, 0xfb02, 0x0141, 0x0152, 0x0160,
        0x0178, 0x017d, 0x0131, 0x0142, 0x0153, 0x0161, 0x017e, 0xfffd,
        0x20ac
    };
    for (int i = 0; i < 33; ++i) {
        if (kHigh[i] == cp && cp != 0xfffd)
            return 0x80 + i;
    }
    return -1;
}

// Decode one UTF-8 code point starting at s[i], advancing i.
uint32_t next_utf8(std::string_view s, size_t &i)
{
    const unsigned char c0 = static_cast< unsigned char >(s[i++]);
    if (c0 < 0x80)
        return c0;
    if ((c0 & 0xe0) == 0xc0 && i < s.size()) {
        const unsigned char c1 = static_cast< unsigned char >(s[i++]);
        return ((uint32_t(c0 & 0x1f)) << 6) | (c1 & 0x3f);
    }
    if ((c0 & 0xf0) == 0xe0 && i + 1 < s.size()) {
        const unsigned char c1 = static_cast< unsigned char >(s[i++]);
        const unsigned char c2 = static_cast< unsigned char >(s[i++]);
        return ((uint32_t(c0 & 0x0f)) << 12) | ((uint32_t(c1 & 0x3f)) << 6) |
               (c2 & 0x3f);
    }
    if ((c0 & 0xf8) == 0xf0 && i + 2 < s.size()) {
        const unsigned char c1 = static_cast< unsigned char >(s[i++]);
        const unsigned char c2 = static_cast< unsigned char >(s[i++]);
        const unsigned char c3 = static_cast< unsigned char >(s[i++]);
        return ((uint32_t(c0 & 0x07)) << 18) | ((uint32_t(c1 & 0x3f)) << 12) |
               ((uint32_t(c2 & 0x3f)) << 6) | (c3 & 0x3f);
    }
    return 0xfffd;
}

bool is_name_delimiter(unsigned char c)
{
    return c == '(' || c == ')' || c == '<' || c == '>' ||
           c == '[' || c == ']' || c == '{' || c == '}' ||
           c == '/' || c == '%' || c == '#';
}

struct serialize_visitor : boost::static_visitor< std::string >
{
    serialize_visitor() {}

    std::string operator()(const ast::null_t &) const { return "null"; }
    std::string operator()(bool b) const { return b ? "true" : "false"; }
    std::string operator()(int i) const { return std::to_string(i); }
    std::string operator()(double d) const { return format_real(d); }

    std::string operator()(const ast::ref_t &r) const
    {
        return std::to_string(r.num) + " " + std::to_string(r.gen) + " R";
    }

    std::string operator()(const ast::name_t &n) const
    {
        return encode_name(n);
    }

    std::string operator()(const ast::string_t &s) const
    {
        if (s.size() >= 2 && s.front() == '<' && s.back() == '>')
            return encode_hex_string(ast::decode_string(s));
        return encode_literal_string(ast::decode_string(s));
    }

    std::string operator()(const ast::array_t &a) const
    {
        std::string out = "[";
        for (size_t i = 0; i < a.size(); ++i) {
            if (i > 0)
                out.push_back(' ');
            out += serialize(a[i]);
        }
        out.push_back(']');
        return out;
    }

    std::string operator()(const ast::dict_t &d) const
    {
        std::string out = "<<";
        for (const auto &[k, v] : d) {
            out.push_back(' ');
            out += encode_name(k);
            out.push_back(' ');
            out += serialize(v);
        }
        out += " >>";
        return out;
    }

    std::string operator()(const ast::stream_t &s) const
    {
        std::string out = "stream\n";
        out.append(s.data(), s.size());
        out += "\nendstream";
        return out;
    }
};

} // namespace

ast::string_t
encode_literal_string(std::string_view bytes)
{
    std::string out;
    out.reserve(bytes.size() + 2);
    out.push_back('(');
    for (unsigned char c : bytes) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '(':  out += "\\(";  break;
        case ')':  out += "\\)";  break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        case '\b': out += "\\b";  break;
        case '\f': out += "\\f";  break;
        default:
            if (c < 0x20 || c >= 0x7f) {
                char oct[5];
                std::snprintf(oct, sizeof oct, "\\%03o", unsigned(c));
                out += oct;
            } else {
                out.push_back(static_cast< char >(c));
            }
            break;
        }
    }
    out.push_back(')');
    return ast::string_t(std::move(out));
}

ast::string_t
encode_hex_string(std::string_view bytes)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(bytes.size() * 2 + 2);
    out.push_back('<');
    for (unsigned char c : bytes) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 0x0f]);
    }
    out.push_back('>');
    return ast::string_t(std::move(out));
}

ast::string_t
encode_text_string(std::string_view utf8)
{
    std::string pdfdoc;
    pdfdoc.reserve(utf8.size());
    bool fits_pdfdoc = true;

    for (size_t i = 0; i < utf8.size();) {
        const uint32_t cp = next_utf8(utf8, i);
        const int b = unicode_to_pdfdoc(cp);
        if (b < 0) {
            fits_pdfdoc = false;
            break;
        }
        pdfdoc.push_back(static_cast< char >(b));
    }

    if (fits_pdfdoc)
        return encode_literal_string(pdfdoc);

    // UTF-16BE with BOM 0xFE 0xFF
    std::string u16;
    u16.reserve(2 + utf8.size() * 2);
    u16.push_back(static_cast< char >(0xfe));
    u16.push_back(static_cast< char >(0xff));
    for (size_t i = 0; i < utf8.size();) {
        const uint32_t cp = next_utf8(utf8, i);
        if (cp <= 0xffff) {
            u16.push_back(static_cast< char >((cp >> 8) & 0xff));
            u16.push_back(static_cast< char >(cp & 0xff));
        } else if (cp <= 0x10ffff) {
            const uint32_t u = cp - 0x10000;
            const uint16_t hi = uint16_t(0xd800 | (u >> 10));
            const uint16_t lo = uint16_t(0xdc00 | (u & 0x3ff));
            u16.push_back(static_cast< char >((hi >> 8) & 0xff));
            u16.push_back(static_cast< char >(hi & 0xff));
            u16.push_back(static_cast< char >((lo >> 8) & 0xff));
            u16.push_back(static_cast< char >(lo & 0xff));
        }
    }
    return encode_hex_string(u16);
}

std::string
format_real(double v)
{
    if (!std::isfinite(v) || std::abs(v) < 1e-9)
        return "0";

    char buf[128];
    if (std::abs(v) >= 1e15) {
        std::snprintf(buf, sizeof buf, "%.0f", v);
        return buf;
    }

    std::snprintf(buf, sizeof buf, "%.6f", v);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0')
            s.pop_back();
        if (!s.empty() && s.back() == '.')
            s.pop_back();
    }
    if (s == "-0" || s.empty())
        return "0";
    return s;
}

std::string
encode_name(const ast::name_t &name)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(name.size() + 4);
    out.push_back('/');

    const size_t start = (!name.empty() && name[0] == '/') ? 1 : 0;
    for (size_t i = start; i < name.size(); ++i) {
        const unsigned char c = static_cast< unsigned char >(name[i]);
        if (c < 0x21 || c > 0x7e || is_name_delimiter(c)) {
            out.push_back('#');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0f]);
        } else {
            out.push_back(static_cast< char >(c));
        }
    }
    return out;
}

std::string
serialize(const ast::obj_t &obj)
{
    return boost::apply_visitor(serialize_visitor{}, obj);
}

std::string
serialize_iobj(int num, int gen, const ast::obj_t &val)
{
    std::string out;
    out += std::to_string(num);
    out.push_back(' ');
    out += std::to_string(gen);
    out += " obj\n";
    out += serialize(val);
    out += "\nendobj\n";
    return out;
}

std::string
serialize_stream(int num, int gen, const ast::dict_t &dict,
                 std::string_view data)
{
    ast::dict_t d = dict;
    ast::value(d, "/Length") = ast::obj_t(int(data.size()));

    std::string out;
    out.reserve(data.size() + 128);
    out += std::to_string(num);
    out.push_back(' ');
    out += std::to_string(gen);
    out += " obj\n";
    out += serialize(ast::obj_t(d));
    out += "\nstream\n";
    out.append(data.data(), data.size());
    out += "\nendstream\nendobj\n";
    return out;
}

} // namespace ypdf::write
