// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include "font.hh"

#include <ypdf/stream/decode.hh>

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace ypdf::render {

namespace ast   = ypdf::parser::ast;
namespace model = ypdf::model;

namespace {

void
append_utf8(std::string &out, uint32_t cp)
{
    if (cp == 0 || cp > 0x10ffffu)
        return;
    if (cp < 0x80u) {
        out.push_back(char(cp));
    } else if (cp < 0x800u) {
        out.push_back(char(0xc0u | (cp >> 6)));
        out.push_back(char(0x80u | (cp & 0x3fu)));
    } else if (cp < 0x10000u) {
        out.push_back(char(0xe0u | (cp >> 12)));
        out.push_back(char(0x80u | ((cp >> 6) & 0x3fu)));
        out.push_back(char(0x80u | (cp & 0x3fu)));
    } else {
        out.push_back(char(0xf0u | (cp >> 18)));
        out.push_back(char(0x80u | ((cp >> 12) & 0x3fu)));
        out.push_back(char(0x80u | ((cp >> 6) & 0x3fu)));
        out.push_back(char(0x80u | (cp & 0x3fu)));
    }
}

// WinAnsiEncoding (ISO 32000-1 Annex D.2): 0x80..0x9F differ from Latin-1.
constexpr uint32_t kWinAnsi80[32] = {
    0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x0000, 0x017D, 0x0000,
    0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178
};

// MacRomanEncoding (ISO 32000-1 Annex D.2): 0x80..0xFF.
constexpr uint32_t kMacRoman80[128] = {
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
    0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
    0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
    0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
    0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
    0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
    0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
    0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
    0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
    0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
    0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
    0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
    0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
    0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7
};

void
fill_winansi(std::array< uint32_t, 256 > &tbl)
{
    for (int i = 0; i < 256; ++i)
        tbl[size_t(i)] = uint32_t(i);
    for (int i = 0; i < 32; ++i)
        tbl[size_t(0x80 + i)] = kWinAnsi80[i];
}

void
fill_macroman(std::array< uint32_t, 256 > &tbl)
{
    for (int i = 0; i < 128; ++i)
        tbl[size_t(i)] = uint32_t(i);
    for (int i = 0; i < 128; ++i)
        tbl[size_t(0x80 + i)] = kMacRoman80[i];
}

// Common Adobe Glyph List names used in /Encoding /Differences.
uint32_t
glyph_name_to_unicode(const std::string &name)
{
    if (name.size() == 1)
        return static_cast< unsigned char >(name[0]);

    // uniXXXX (4 hex digits)
    if (name.size() == 7 && name.compare(0, 3, "uni") == 0) {
        uint32_t v = 0;
        bool ok = true;
        for (size_t i = 3; i < 7; ++i) {
            const char c = name[i];
            if ('0' <= c && c <= '9') v = (v << 4) | uint32_t(c - '0');
            else if ('A' <= c && c <= 'F') v = (v << 4) | uint32_t(c - 'A' + 10);
            else if ('a' <= c && c <= 'f') v = (v << 4) | uint32_t(c - 'a' + 10);
            else { ok = false; break; }
        }
        if (ok)
            return v;
    }

    static const std::unordered_map< std::string, uint32_t > agl = {
        { "space", 0x0020 }, { "exclam", 0x0021 }, { "quotedbl", 0x0022 },
        { "numbersign", 0x0023 }, { "dollar", 0x0024 }, { "percent", 0x0025 },
        { "ampersand", 0x0026 }, { "quotesingle", 0x0027 }, { "parenleft", 0x0028 },
        { "parenright", 0x0029 }, { "asterisk", 0x002A }, { "plus", 0x002B },
        { "comma", 0x002C }, { "hyphen", 0x002D }, { "minus", 0x2212 },
        { "period", 0x002E }, { "slash", 0x002F }, { "zero", 0x0030 },
        { "one", 0x0031 }, { "two", 0x0032 }, { "three", 0x0033 },
        { "four", 0x0034 }, { "five", 0x0035 }, { "six", 0x0036 },
        { "seven", 0x0037 }, { "eight", 0x0038 }, { "nine", 0x0039 },
        { "colon", 0x003A }, { "semicolon", 0x003B }, { "less", 0x003C },
        { "equal", 0x003D }, { "greater", 0x003E }, { "question", 0x003F },
        { "at", 0x0040 }, { "bracketleft", 0x005B }, { "backslash", 0x005C },
        { "bracketright", 0x005D }, { "asciicircum", 0x005E }, { "underscore", 0x005F },
        { "grave", 0x0060 }, { "braceleft", 0x007B }, { "bar", 0x007C },
        { "braceright", 0x007D }, { "asciitilde", 0x007E },
        { "endash", 0x2013 }, { "emdash", 0x2014 }, { "quoteleft", 0x2018 },
        { "quoteright", 0x2019 }, { "quotedblleft", 0x201C }, { "quotedblright", 0x201D },
        { "bullet", 0x2022 }, { "ellipsis", 0x2026 }, { "fi", 0xFB01 },
        { "fl", 0xFB02 }, { "ff", 0xFB00 }, { "ffi", 0xFB03 }, { "ffl", 0xFB04 },
        { "Euro", 0x20AC }, { "trademark", 0x2122 }, { "copyright", 0x00A9 },
        { "registered", 0x00AE }, { "degree", 0x00B0 }, { "plusminus", 0x00B1 },
        { "multiply", 0x00D7 }, { "divide", 0x00F7 }, { "section", 0x00A7 },
        { "paragraph", 0x00B6 }, { "nbspace", 0x00A0 }, { "nonbreakingspace", 0x00A0 }
    };

    if (const auto it = agl.find(name); it != agl.end())
        return it->second;
    return 0;
}

double
as_num(const ast::obj_t &o, double def = 0.0)
{
    if (const int *i = ast::get_if< int >(o))
        return double(*i);
    if (const double *d = ast::get_if< double >(o))
        return *d;
    return def;
}

std::string
decode_stream_obj(model::doc_t &doc, const ast::obj_t &ref_obj)
{
    const auto sv = model::resolve_stream(doc, ref_obj);
    if (!sv)
        return {};
    const auto resolver = [&doc](const ast::ref_t &r) {
        return &model::fetch(doc, r);
    };
    std::string raw(sv->data->begin(), sv->data->end());
    return ypdf::stream::decode(*sv->dict, raw, resolver).value_or(std::string{});
}

// Match a PDF BaseFont name (including Standard-14 names and subset prefixes
// like "ABCDEF+Helvetica-Bold") to a local font file via Fontconfig.
std::string
match_system_font(const std::string &base_name)
{
    std::string clean = base_name;
    if (!clean.empty() && clean[0] == '/')
        clean.erase(0, 1);
    if (const auto plus = clean.find('+'); plus != std::string::npos)
        clean.erase(0, plus + 1);

    std::string lower = clean;
    for (char &c : lower)
        c = char(std::tolower(static_cast< unsigned char >(c)));

    const char *family = "sans-serif";
    if (lower.find("times") != std::string::npos ||
        lower.find("serif") != std::string::npos ||
        lower.find("garamond") != std::string::npos ||
        lower.find("palatino") != std::string::npos ||
        lower.find("cmr") != std::string::npos) {
        family = "serif";
    } else if (lower.find("courier") != std::string::npos ||
               lower.find("mono") != std::string::npos ||
               lower.find("cmtt") != std::string::npos ||
               lower.find("consol") != std::string::npos) {
        family = "monospace";
    }

    const bool bold =
        lower.find("bold") != std::string::npos ||
        lower.find("black") != std::string::npos ||
        lower.find("heavy") != std::string::npos ||
        lower.find("demi") != std::string::npos;

    const bool italic =
        lower.find("italic") != std::string::npos ||
        lower.find("oblique") != std::string::npos ||
        lower.find("slant") != std::string::npos;

    FcPattern *pat = FcPatternCreate();
    FcPatternAddString(pat, FC_FAMILY, reinterpret_cast< const FcChar8 * >(family));
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcConfigSubstitute(nullptr, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);

    FcResult res = FcResultMatch;
    FcPattern *match = FcFontMatch(nullptr, pat, &res);
    std::string path;
    if (match) {
        FcChar8 *file = nullptr;
        if (FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file)
            path = reinterpret_cast< const char * >(file);
        FcPatternDestroy(match);
    }
    FcPatternDestroy(pat);
    return path;
}

// Parse a hex token like "<0041>" into bytes.
bool
read_hex_token(const std::string &s, size_t &pos, std::vector< uint8_t > &out)
{
    while (pos < s.size() && std::isspace(static_cast< unsigned char >(s[pos])))
        ++pos;
    if (pos >= s.size() || s[pos] != '<')
        return false;
    ++pos;

    out.clear();
    int hi = -1;
    while (pos < s.size() && s[pos] != '>') {
        const char c = s[pos++];
        int v = -1;
        if ('0' <= c && c <= '9') v = c - '0';
        else if ('a' <= c && c <= 'f') v = c - 'a' + 10;
        else if ('A' <= c && c <= 'F') v = c - 'A' + 10;
        else continue;

        if (hi < 0)
            hi = v;
        else {
            out.push_back(uint8_t((hi << 4) | v));
            hi = -1;
        }
    }
    if (pos < s.size() && s[pos] == '>')
        ++pos;
    if (hi >= 0)
        out.push_back(uint8_t(hi << 4));
    return true;
}

uint32_t
bytes_to_u32(const std::vector< uint8_t > &b)
{
    uint32_t v = 0;
    for (uint8_t x : b)
        v = (v << 8) | x;
    return v;
}

std::string
utf16be_to_utf8(const std::vector< uint8_t > &b)
{
    std::string out;
    for (size_t i = 0; i + 1 < b.size(); i += 2) {
        uint32_t w1 = (uint32_t(b[i]) << 8) | b[i + 1];
        if (w1 >= 0xD800u && w1 <= 0xDBFFu && i + 3 < b.size()) {
            uint32_t w2 = (uint32_t(b[i + 2]) << 8) | b[i + 3];
            if (w2 >= 0xDC00u && w2 <= 0xDFFFu) {
                w1 = 0x10000u + (((w1 - 0xD800u) << 10) | (w2 - 0xDC00u));
                i += 2;
            }
        }
        append_utf8(out, w1);
    }
    if (b.size() == 1 && b[0] != 0)
        append_utf8(out, b[0]);
    return out;
}

void
load_cid_widths(model::doc_t &doc, const ast::dict_t &cid_font, font_t &f)
{
    if (const ast::obj_t *dw = model::resolve(doc, cid_font, "/DW"))
        f.default_width = as_num(*dw, 1000.0);
    else
        f.default_width = 1000.0;

    const auto *warr = model::resolve_if< ast::array_t >(doc, cid_font, "/W");
    if (!warr)
        return;

    for (size_t i = 0; i < warr->size();) {
        const ast::obj_t *first_obj = model::resolve(doc, (*warr)[i]);
        if (!first_obj || i + 1 >= warr->size())
            break;
        const int c1 = int(as_num(*first_obj, -1));
        const ast::obj_t *second = model::resolve(doc, (*warr)[i + 1]);
        if (!second)
            break;

        if (const auto *list = ast::get_if< ast::array_t >(*second)) {
            for (size_t j = 0; j < list->size(); ++j)
                if (const ast::obj_t *v = model::resolve(doc, (*list)[j]))
                    f.cid_widths[uint32_t(c1 + int(j))] = as_num(*v, f.default_width);
            i += 2;
        } else if (i + 2 < warr->size()) {
            const int c2 = int(as_num(*second, c1 - 1));
            const ast::obj_t *wobj = model::resolve(doc, (*warr)[i + 2]);
            const double w = wobj ? as_num(*wobj, f.default_width) : f.default_width;
            for (int c = c1; c <= c2 && c - c1 < 65536; ++c)
                f.cid_widths[uint32_t(c)] = w;
            i += 3;
        } else {
            break;
        }
    }
}

void
load_encoding(model::doc_t &doc, const ast::dict_t &font_dict, font_t &f)
{
    fill_winansi(f.enc_unicode);

    const ast::obj_t *enc = model::resolve(doc, font_dict, "/Encoding");
    if (!enc)
        return;

    auto apply_base = [&](const ast::name_t &n) {
        if (n == "/MacRomanEncoding")
            fill_macroman(f.enc_unicode);
        else
            fill_winansi(f.enc_unicode);
    };

    if (const auto *n = ast::get_if< ast::name_t >(*enc)) {
        apply_base(*n);
        return;
    }

    const auto *ed = ast::get_if< ast::dict_t >(*enc);
    if (!ed)
        return;

    if (const auto *base = model::resolve_if< ast::name_t >(doc, *ed, "/BaseEncoding"))
        apply_base(*base);

    const auto *diffs = model::resolve_if< ast::array_t >(doc, *ed, "/Differences");
    if (!diffs)
        return;

    int code = 0;
    for (const auto &item : *diffs) {
        const ast::obj_t *v = model::resolve(doc, item);
        if (!v)
            continue;
        if (const int *n = ast::get_if< int >(*v)) {
            code = *n;
        } else if (const auto *nm = ast::get_if< ast::name_t >(*v)) {
            if (code >= 0 && code < 256) {
                std::string gname = *nm;
                if (!gname.empty() && gname[0] == '/')
                    gname.erase(0, 1);
                f.enc_names[size_t(code)] = gname;
                if (const uint32_t u = glyph_name_to_unicode(gname))
                    f.enc_unicode[size_t(code)] = u;
            }
            ++code;
        }
    }
}

} // namespace

std::unordered_map< uint32_t, std::string >
parse_tounicode_cmap(const std::string &cmap)
{
    std::unordered_map< uint32_t, std::string > map;

    auto skip_ws = [&](size_t &p) {
        while (p < cmap.size() && std::isspace(static_cast< unsigned char >(cmap[p])))
            ++p;
    };

    // Scan for every beginbfchar ... endbfchar block.
    for (size_t pos = 0; (pos = cmap.find("beginbfchar", pos)) != std::string::npos;) {
        pos += 11;
        const size_t end = cmap.find("endbfchar", pos);
        if (end == std::string::npos)
            break;

        std::vector< uint8_t > src, dst;
        while (pos < end) {
            skip_ws(pos);
            if (pos >= end)
                break;
            if (!read_hex_token(cmap, pos, src) || !read_hex_token(cmap, pos, dst))
                break;
            const std::string u = utf16be_to_utf8(dst);
            if (!u.empty())
                map[bytes_to_u32(src)] = u;
        }
        pos = end + 9;
    }

    // Scan for every beginbfrange ... endbfrange block.
    for (size_t pos = 0; (pos = cmap.find("beginbfrange", pos)) != std::string::npos;) {
        pos += 12;
        const size_t end = cmap.find("endbfrange", pos);
        if (end == std::string::npos)
            break;

        std::vector< uint8_t > lo_b, hi_b, dst_b;
        while (pos < end) {
            skip_ws(pos);
            if (pos >= end)
                break;
            if (!read_hex_token(cmap, pos, lo_b) || !read_hex_token(cmap, pos, hi_b))
                break;
            const uint32_t lo = bytes_to_u32(lo_b);
            const uint32_t hi = bytes_to_u32(hi_b);

            skip_ws(pos);
            if (pos < end && cmap[pos] == '[') {
                ++pos;
                for (uint32_t c = lo; c <= hi && pos < end; ++c) {
                    skip_ws(pos);
                    if (pos < end && cmap[pos] == ']') {
                        ++pos;
                        break;
                    }
                    if (!read_hex_token(cmap, pos, dst_b))
                        break;
                    const std::string u = utf16be_to_utf8(dst_b);
                    if (!u.empty())
                        map[c] = u;
                }
                while (pos < end && cmap[pos] != ']')
                    ++pos;
                if (pos < end && cmap[pos] == ']')
                    ++pos;
            } else {
                if (!read_hex_token(cmap, pos, dst_b))
                    break;
                const uint32_t span = (hi >= lo) ? std::min< uint32_t >(hi - lo, 65535u) : 0u;
                for (uint32_t off = 0; off <= span; ++off) {
                    std::vector< uint8_t > cur = dst_b;
                    // Increment the last code unit per ISO 32000-1 §9.10.3.
                    if (cur.size() >= 2) {
                        uint32_t last = ((uint32_t(cur[cur.size() - 2]) << 8) |
                                         cur[cur.size() - 1]) + off;
                        cur[cur.size() - 2] = uint8_t((last >> 8) & 0xffu);
                        cur[cur.size() - 1] = uint8_t(last & 0xffu);
                    } else if (cur.size() == 1) {
                        cur[0] = uint8_t((cur[0] + off) & 0xffu);
                    }
                    const std::string u = utf16be_to_utf8(cur);
                    if (!u.empty())
                        map[lo + off] = u;
                }
            }
        }
        pos = end + 10;
    }

    return map;
}

font_t::~font_t()
{
    if (cairo_face)
        cairo_font_face_destroy(cairo_face);
    if (ft_face)
        FT_Done_Face(ft_face);
}

std::vector< decoded_glyph_t >
font_t::decode(const std::string &raw_bytes) const
{
    std::vector< decoded_glyph_t > out;

    const size_t step = is_cid ? 2 : 1;
    for (size_t i = 0; i + step <= raw_bytes.size(); i += step) {
        uint32_t code = 0;
        if (is_cid) {
            code = (uint32_t(static_cast< unsigned char >(raw_bytes[i])) << 8) |
                   uint32_t(static_cast< unsigned char >(raw_bytes[i + 1]));
        } else {
            code = static_cast< unsigned char >(raw_bytes[i]);
        }

        decoded_glyph_t g;
        g.code = code;

        // 1. Unicode text (/ToUnicode wins over encoding table).
        uint32_t primary_cp = 0;
        if (const auto it = to_unicode.find(code); it != to_unicode.end()) {
            g.utf8 = it->second;
            // Decode first UTF-8 codepoint for fallback glyph lookup.
            const unsigned char b0 = static_cast< unsigned char >(g.utf8[0]);
            if (b0 < 0x80u)
                primary_cp = b0;
            else if ((b0 & 0xe0u) == 0xc0u && g.utf8.size() >= 2)
                primary_cp = ((b0 & 0x1fu) << 6) |
                             (static_cast< unsigned char >(g.utf8[1]) & 0x3fu);
            else if ((b0 & 0xf0u) == 0xe0u && g.utf8.size() >= 3)
                primary_cp = ((b0 & 0x0fu) << 12) |
                             ((static_cast< unsigned char >(g.utf8[1]) & 0x3fu) << 6) |
                             (static_cast< unsigned char >(g.utf8[2]) & 0x3fu);
        } else if (!is_cid && code < 256) {
            primary_cp = enc_unicode[code];
            if (primary_cp != 0)
                append_utf8(g.utf8, primary_cp);
        }

        // 2. Glyph index (GID) for FreeType/Cairo.
        if (ft_face) {
            if (is_cid) {
                if (!cid_to_gid.empty() && code < cid_to_gid.size()) {
                    g.gid = cid_to_gid[code];
                } else if (is_embedded && cid_identity) {
                    g.gid = code;
                } else if (primary_cp) {
                    g.gid = FT_Get_Char_Index(ft_face, primary_cp);
                }
            } else {
                if (!enc_names[code].empty() && FT_HAS_GLYPH_NAMES(ft_face))
                    g.gid = FT_Get_Name_Index(
                        ft_face, const_cast< char * >(enc_names[code].c_str()));
                if (g.gid == 0 && primary_cp)
                    g.gid = FT_Get_Char_Index(ft_face, primary_cp);
                if (g.gid == 0)
                    g.gid = FT_Get_Char_Index(ft_face, 0xF000u | code);
                if (g.gid == 0 && is_embedded)
                    g.gid = FT_Get_Char_Index(ft_face, code);
            }
        }

        // 3. Horizontal advance width in 1/1000 em.
        bool have_w = false;
        if (is_cid) {
            if (const auto it = cid_widths.find(code); it != cid_widths.end()) {
                g.width = it->second;
                have_w = true;
            } else {
                g.width = default_width;
                have_w = true;
            }
        } else {
            const int idx = int(code) - first_char;
            if (idx >= 0 && size_t(idx) < widths.size()) {
                g.width = is_type3
                              ? widths[size_t(idx)] *
                                    std::hypot(font_matrix[0], font_matrix[1]) * 1000.0
                              : widths[size_t(idx)];
                have_w = true;
            }
        }

        if (!have_w && ft_face && g.gid != 0 && ft_face->units_per_EM > 0) {
            if (FT_Load_Glyph(ft_face, g.gid, FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) == 0) {
                g.width = double(ft_face->glyph->metrics.horiAdvance) * 1000.0 /
                          double(ft_face->units_per_EM);
                have_w = true;
            }
        }
        if (!have_w)
            g.width = default_width;

        out.push_back(std::move(g));
    }

    return out;
}

font_cache_t::font_cache_t()
{
    FT_Init_FreeType(&ft_lib);
    FcInit();
}

font_cache_t::~font_cache_t()
{
    cache.clear(); // destroy cairo_face and ft_face before FT_Done_FreeType
    if (ft_lib)
        FT_Done_FreeType(ft_lib);
}

const font_t *
font_cache_t::get(model::doc_t &doc, const ast::dict_t &font_dict)
{
    if (const auto it = cache.find(&font_dict); it != cache.end())
        return it->second.get();

    auto f = std::make_unique< font_t >();

    // Parse /ToUnicode if present (applies to both simple and Type0 fonts).
    if (const ast::obj_t *tu = ast::lookup(font_dict, "/ToUnicode")) {
        const std::string cmap = decode_stream_obj(doc, *tu);
        if (!cmap.empty())
            f->to_unicode = parse_tounicode_cmap(cmap);
    }

    const auto *subtype = model::resolve_if< ast::name_t >(doc, font_dict, "/Subtype");
    const ast::dict_t *desc_owner = &font_dict;

    if (subtype && *subtype == "/Type0") {
        f->is_cid = true;
        if (const auto *enc = model::resolve_if< ast::name_t >(doc, font_dict, "/Encoding"))
            f->cid_identity = (*enc == "/Identity-H" || *enc == "/Identity-V");

        if (const auto *descs = model::resolve_if< ast::array_t >(doc, font_dict, "/DescendantFonts");
            descs && !descs->empty()) {
            if (const auto *cid_font = model::resolve_if< ast::dict_t >(doc, (*descs)[0])) {
                desc_owner = cid_font;
                load_cid_widths(doc, *cid_font, *f);

                if (const ast::obj_t *map_obj = ast::lookup(*cid_font, "/CIDToGIDMap")) {
                    if (const auto *mn = model::resolve_if< ast::name_t >(doc, *map_obj)) {
                        if (*mn == "/Identity")
                            f->cid_identity = true;
                    } else {
                        const std::string raw = decode_stream_obj(doc, *map_obj);
                        f->cid_to_gid.reserve(raw.size() / 2);
                        for (size_t i = 0; i + 1 < raw.size(); i += 2) {
                            const uint16_t gid =
                                uint16_t((uint16_t(static_cast< unsigned char >(raw[i])) << 8) |
                                         static_cast< unsigned char >(raw[i + 1]));
                            f->cid_to_gid.push_back(gid);
                        }
                    }
                }
            }
        }
    } else {
        load_encoding(doc, font_dict, *f);

        if (const int *fc = model::resolve_if< int >(doc, font_dict, "/FirstChar"))
            f->first_char = *fc;

        if (const auto *warr = model::resolve_if< ast::array_t >(doc, font_dict, "/Widths")) {
            f->widths.reserve(warr->size());
            for (const auto &e : *warr) {
                const ast::obj_t *v = model::resolve(doc, e);
                f->widths.push_back(v ? as_num(*v, 500.0) : 500.0);
            }
        }

        if (subtype && *subtype == "/Type3") {
            f->is_type3 = true;
            if (const auto *fm = model::resolve_if< ast::array_t >(doc, font_dict, "/FontMatrix");
                fm && fm->size() == 6) {
                for (size_t i = 0; i < 6; ++i) {
                    const ast::obj_t *v = model::resolve(doc, (*fm)[i]);
                    f->font_matrix[i] = v ? as_num(*v, f->font_matrix[i]) : f->font_matrix[i];
                }
            }
            f->char_procs      = model::resolve_if< ast::dict_t >(doc, font_dict, "/CharProcs");
            f->type3_resources = model::resolve_if< ast::dict_t >(doc, font_dict, "/Resources");
        }
    }

    // Try embedded font program first (/FontFile2, /FontFile3, /FontFile).
    if (ft_lib && !f->is_type3) {
        if (const auto *fd = model::resolve_if< ast::dict_t >(doc, *desc_owner, "/FontDescriptor")) {
            if (const ast::obj_t *mw = model::resolve(doc, *fd, "/MissingWidth"))
                f->default_width = as_num(*mw, f->default_width);

            for (const char *key : { "/FontFile2", "/FontFile3", "/FontFile" }) {
                const ast::obj_t *ff = ast::lookup(*fd, key);
                if (!ff)
                    continue;
                const std::string prog = decode_stream_obj(doc, *ff);
                if (prog.empty())
                    continue;

                f->bytes.assign(prog.begin(), prog.end());
                if (FT_New_Memory_Face(ft_lib, f->bytes.data(),
                                       FT_Long(f->bytes.size()), 0, &f->ft_face) == 0) {
                    f->is_embedded = true;
                    break;
                }
                f->bytes.clear();
            }
        }

        // Fall back to Fontconfig matching on /BaseFont (Standard-14 & unembedded).
        if (!f->ft_face) {
            std::string base;
            if (const auto *bn = model::resolve_if< ast::name_t >(doc, font_dict, "/BaseFont"))
                base = *bn;
            const std::string path = match_system_font(base);
            if (!path.empty())
                FT_New_Face(ft_lib, path.c_str(), 0, &f->ft_face);
        }

        if (f->ft_face)
            f->cairo_face = cairo_ft_font_face_create_for_ft_face(f->ft_face, 0);
    }

    const font_t *ptr = f.get();
    cache.emplace(&font_dict, std::move(f));
    return ptr;
}

} // namespace ypdf::render
