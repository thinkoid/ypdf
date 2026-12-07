// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/parser/ast/string.hh>

#include <cstdint>

namespace ypdf::parser::ast {

namespace {

inline int hexval(unsigned char c)
{
    if ('0' <= c && c <= '9') return c - '0';
    if ('a' <= c && c <= 'f') return c - 'a' + 10;
    if ('A' <= c && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string decode_hex(const string_t &s)
{
    std::string out;
    out.reserve(s.size() / 2);

    int hi = -1;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        const int v = hexval(static_cast< unsigned char >(s[i]));
        if (v < 0)
            continue;

        if (hi < 0) {
            hi = v;
        } else {
            out.push_back(static_cast< char >((hi << 4) | v));
            hi = -1;
        }
    }

    // Odd trailing hex digit is padded with a trailing zero nibble (§7.3.4.3).
    if (hi >= 0)
        out.push_back(static_cast< char >(hi << 4));

    return out;
}

std::string decode_literal(const string_t &s)
{
    std::string out;
    out.reserve(s.size() - 2);

    const size_t end = s.size() - 1;
    for (size_t i = 1; i < end;) {
        const char c = s[i];

        // Unescaped CR or CRLF normalizes to LF (§7.3.4.2).
        if (c == '\r') {
            out.push_back('\n');
            ++i;
            if (i < end && s[i] == '\n')
                ++i;
            continue;
        }

        if (c != '\\') {
            out.push_back(c);
            ++i;
            continue;
        }

        if (++i >= end)
            break;

        const char e = s[i];
        switch (e) {
        case 'n':  out.push_back('\n'); ++i; break;
        case 'r':  out.push_back('\r'); ++i; break;
        case 't':  out.push_back('\t'); ++i; break;
        case 'b':  out.push_back('\b'); ++i; break;
        case 'f':  out.push_back('\f'); ++i; break;
        case '(':  out.push_back('(');  ++i; break;
        case ')':  out.push_back(')');  ++i; break;
        case '\\': out.push_back('\\'); ++i; break;

        // Line continuation: backslash + EOL produces no output (§7.3.4.2).
        case '\r':
            ++i;
            if (i < end && s[i] == '\n')
                ++i;
            break;

        case '\n':
            ++i;
            break;

        default:
            if ('0' <= e && e <= '7') {
                int v = e - '0';
                ++i;
                for (int k = 0; k < 2 && i < end && '0' <= s[i] && s[i] <= '7';
                     ++k, ++i)
                    v = v * 8 + (s[i] - '0');
                out.push_back(static_cast< char >(v & 0xff));
            } else {
                // Unknown escape: ignore the backslash (§7.3.4.2).
                out.push_back(e);
                ++i;
            }
            break;
        }
    }

    return out;
}

} // namespace

std::string decode_string(const string_t &s)
{
    if (s.size() >= 2 && s.front() == '<' && s.back() == '>')
        return decode_hex(s);

    if (s.size() >= 2 && s.front() == '(' && s.back() == ')')
        return decode_literal(s);

    return std::string(s);
}

namespace {

void append_utf8(std::string &out, uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast< char >(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast< char >(0xc0 | (cp >> 6)));
        out.push_back(static_cast< char >(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast< char >(0xe0 | (cp >> 12)));
        out.push_back(static_cast< char >(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast< char >(0x80 | (cp & 0x3f)));
    } else if (cp <= 0x10ffff) {
        out.push_back(static_cast< char >(0xf0 | (cp >> 18)));
        out.push_back(static_cast< char >(0x80 | ((cp >> 12) & 0x3f)));
        out.push_back(static_cast< char >(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast< char >(0x80 | (cp & 0x3f)));
    }
}

// ISO 32000-1 Annex D Table D.2: PDFDocEncoding 0x80..0xA0 -> Unicode.
constexpr uint16_t kPdfDocHigh[33] = {
    0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, // 80..87
    0x2039, 0x203a, 0x2212, 0x2030, 0x201e, 0x201c, 0x201d, 0x2018, // 88..8F
    0x2019, 0x201a, 0x2122, 0xfb01, 0xfb02, 0x0141, 0x0152, 0x0160, // 90..97
    0x0178, 0x017d, 0x0131, 0x0142, 0x0153, 0x0161, 0x017e, 0xfffd, // 98..9F
    0x20ac                                                           // A0
};

} // namespace

std::string decode_text_string(const string_t &s)
{
    const std::string raw = decode_string(s);
    const size_t n = raw.size();

    // UTF-16BE BOM (ISO 32000-1 §7.9.2.2)
    if (n >= 2 && static_cast< unsigned char >(raw[0]) == 0xfe &&
        static_cast< unsigned char >(raw[1]) == 0xff) {
        std::string out;
        out.reserve(n);
        for (size_t i = 2; i + 1 < n; i += 2) {
            uint32_t u = (uint32_t(static_cast< unsigned char >(raw[i])) << 8) |
                         uint32_t(static_cast< unsigned char >(raw[i + 1]));
            if (u >= 0xd800 && u <= 0xdbff && i + 3 < n) {
                const uint32_t lo =
                    (uint32_t(static_cast< unsigned char >(raw[i + 2])) << 8) |
                    uint32_t(static_cast< unsigned char >(raw[i + 3]));
                if (lo >= 0xdc00 && lo <= 0xdfff) {
                    u = 0x10000 + (((u - 0xd800) << 10) | (lo - 0xdc00));
                    i += 2;
                }
            }
            append_utf8(out, u);
        }
        return out;
    }

    // UTF-8 BOM (ISO 32000-2 §7.9.2.2)
    if (n >= 3 && static_cast< unsigned char >(raw[0]) == 0xef &&
        static_cast< unsigned char >(raw[1]) == 0xbb &&
        static_cast< unsigned char >(raw[2]) == 0xbf) {
        return raw.substr(3);
    }

    // PDFDocEncoding
    std::string out;
    out.reserve(n);
    for (unsigned char b : raw) {
        if (b < 0x80)
            out.push_back(static_cast< char >(b));
        else if (b <= 0xa0)
            append_utf8(out, kPdfDocHigh[b - 0x80]);
        else
            append_utf8(out, b);
    }
    return out;
}

} // namespace ypdf::parser::ast
