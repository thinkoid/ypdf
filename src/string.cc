// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/parser/ast/string.hh>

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

} // namespace ypdf::parser::ast
