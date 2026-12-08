// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/write/form.hh>

#include <ypdf/content/parse.hh>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <unordered_set>

namespace ypdf::write {

namespace {

constexpr int kFfMultiline = 1 << 12;
constexpr int kFfRadio     = 1 << 15;
constexpr int kFfPushbtn   = 1 << 16;
constexpr int kFfComb      = 1 << 24;

void erase_key(ast::dict_t &d, const char *key)
{
    d.erase(std::remove_if(d.begin(), d.end(),
                           [key](const auto &kv) {
                               return std::get< 0 >(kv) == key;
                           }),
            d.end());
}

double op_num(const ast::obj_t &o)
{
    if (const int *i = ast::get_if< int >(o))
        return double(*i);
    if (const double *d = ast::get_if< double >(o))
        return *d;
    return 0.0;
}

std::string lower_ascii(std::string_view s)
{
    std::string out(s);
    for (char &c : out)
        c = static_cast< char >(std::tolower(static_cast< unsigned char >(c)));
    return out;
}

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
    return '?';
}

// Convert UTF-8 text to WinAnsi (CP1252) bytes for Base-14 Type 1 fonts.
std::string utf8_to_winansi(std::string_view utf8)
{
    std::string out;
    out.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size();) {
        const uint32_t cp = next_utf8(utf8, i);
        if (cp < 0x80 || (cp >= 0xa0 && cp <= 0xff)) {
            out.push_back(static_cast< char >(cp));
        } else {
            switch (cp) {
            case 0x20ac: out.push_back(char(0x80)); break; // Euro
            case 0x2018: out.push_back(char(0x91)); break; // lsquo
            case 0x2019: out.push_back(char(0x92)); break; // rsquo
            case 0x201c: out.push_back(char(0x93)); break; // ldquo
            case 0x201d: out.push_back(char(0x94)); break; // rdquo
            case 0x2022: out.push_back(char(0x95)); break; // bullet
            case 0x2013: out.push_back(char(0x96)); break; // endash
            case 0x2014: out.push_back(char(0x97)); break; // emdash
            case 0x2212: out.push_back('-');        break; // minus
            default:     out.push_back('?');        break;
            }
        }
    }
    return out;
}

bool is_monospace(const ast::name_t &base_font)
{
    return base_font.find("Courier") != std::string::npos;
}

// Approximate glyph advance in em units for Helvetica/Times/Courier layout.
double approx_char_em(unsigned char c, bool mono)
{
    if (mono)
        return 0.60;
    if (c == ' ')
        return 0.278;
    if (c == 'i' || c == 'l' || c == 'I' || c == '.' || c == ',' ||
        c == ':' || c == ';' || c == '!' || c == '|' || c == '\'' || c == 'j')
        return 0.278;
    if (c == 'f' || c == 't' || c == 'r' || c == '(' || c == ')' ||
        c == '[' || c == ']' || c == '-' || c == '/')
        return 0.333;
    if (c == 'm' || c == 'w' || c == 'M' || c == 'W' || c == '@' || c == '%')
        return 0.833;
    if (c >= '0' && c <= '9')
        return 0.556;
    if (c >= 'A' && c <= 'Z')
        return 0.667;
    return 0.520;
}

double approx_text_width(std::string_view winansi, double font_size, bool mono)
{
    double em = 0.0;
    for (unsigned char c : winansi)
        em += approx_char_em(c, mono);
    return em * font_size;
}

// Word-wrap a single paragraph of WinAnsi text to fit max_w.
std::vector< std::string >
wrap_paragraph(std::string_view para, double max_w, double font_size, bool mono)
{
    std::vector< std::string > lines;
    if (para.empty()) {
        lines.emplace_back();
        return lines;
    }

    std::string cur;
    size_t i = 0;
    while (i < para.size()) {
        size_t j = i;
        while (j < para.size() && para[j] != ' ')
            ++j;
        const std::string_view word = para.substr(i, j - i);

        std::string cand = cur.empty() ? std::string(word)
                                       : (cur + " " + std::string(word));
        if (!cur.empty() && approx_text_width(cand, font_size, mono) > max_w) {
            lines.push_back(std::move(cur));
            cur = std::string(word);
        } else {
            cur = std::move(cand);
        }

        i = j;
        while (i < para.size() && para[i] == ' ')
            ++i;
    }
    if (!cur.empty() || lines.empty())
        lines.push_back(std::move(cur));
    return lines;
}

// Generate PDF text drawing operators for <text> inside box (0,0)-(w,h).
// Caller provides font resource key <font_key> (e.g. "/Helv" or "/YpdfF0").
std::string
build_text_ops(double w, double h,
               std::string_view text,
               const ast::name_t &font_key,
               const ast::name_t &base_font,
               double requested_size,
               const std::string &color_ops,
               int q, int ff, int max_len)
{
    if (text.empty() || w <= 0.0 || h <= 0.0)
        return {};

    const std::string wa = utf8_to_winansi(text);
    const bool mono = is_monospace(base_font);
    const bool multiline = (ff & kFfMultiline) != 0;
    const bool comb = (ff & kFfComb) != 0 && max_len > 0;
    const double pad = std::min(2.0, w * 0.05);

    double fs = requested_size;
    if (fs <= 0.0) {
        if (multiline) {
            fs = 10.0;
        } else {
            fs = std::clamp(h * 0.65, 6.0, 12.0);
            if (!comb) {
                const double tw = approx_text_width(wa, fs, mono);
                const double avail = std::max(1.0, w - 2.0 * pad);
                if (tw > avail)
                    fs = std::max(5.0, fs * (avail / tw));
            }
        }
    } else if (!multiline && h > 4.0 && fs > h * 0.95) {
        fs = std::max(5.0, h * 0.78);
    }

    std::string ops;
    ops += "BT\n";
    ops += encode_name(font_key) + " " + format_real(fs) + " Tf\n";
    if (!color_ops.empty())
        ops += color_ops + "\n";

    if (comb) {
        const double cell_w = w / double(max_len);
        const double y = std::max(1.5, (h - fs * 0.72) * 0.5);
        const size_t count = std::min< size_t >(wa.size(), size_t(max_len));
        for (size_t i = 0; i < count; ++i) {
            const double cw = approx_char_em(static_cast< unsigned char >(wa[i]), mono) * fs;
            const double x = double(i) * cell_w + std::max(0.0, (cell_w - cw) * 0.5);
            const std::string_view ch(&wa[i], 1);
            ops += "1 0 0 1 " + format_real(x) + " " + format_real(y) + " Tm " +
                   std::string(encode_literal_string(ch)) + " Tj\n";
        }
    } else if (multiline) {
        std::vector< std::string > all_lines;
        const double max_w = std::max(1.0, w - 2.0 * pad);
        size_t pos = 0;
        while (pos <= wa.size()) {
            size_t nl = wa.find('\n', pos);
            if (nl == std::string::npos)
                nl = wa.size();
            std::string_view para(wa.data() + pos, nl - pos);
            if (!para.empty() && para.back() == '\r')
                para.remove_suffix(1);
            auto wrapped = wrap_paragraph(para, max_w, fs, mono);
            all_lines.insert(all_lines.end(), wrapped.begin(), wrapped.end());
            if (nl == wa.size())
                break;
            pos = nl + 1;
        }

        const double leading = fs * 1.2;
        double y = h - pad - fs * 0.95;
        for (const auto &line : all_lines) {
            if (y < -fs)
                break;
            const double lw = approx_text_width(line, fs, mono);
            double x = pad;
            if (q == 1)
                x = std::max(pad, (w - lw) * 0.5);
            else if (q == 2)
                x = std::max(pad, w - pad - lw);

            ops += "1 0 0 1 " + format_real(x) + " " + format_real(y) + " Tm " +
                   std::string(encode_literal_string(line)) + " Tj\n";
            y -= leading;
        }
    } else {
        const double tw = approx_text_width(wa, fs, mono);
        double x = pad;
        if (q == 1)
            x = std::max(pad, (w - tw) * 0.5);
        else if (q == 2)
            x = std::max(pad, w - pad - tw);
        const double y = std::max(1.5, (h - fs * 0.72) * 0.5);

        ops += format_real(x) + " " + format_real(y) + " Td\n";
        ops += std::string(encode_literal_string(wa)) + " Tj\n";
    }

    ops += "ET\n";
    return ops;
}

std::string
build_check_ops(double w, double h, check_style_t style)
{
    if (w <= 0.0 || h <= 0.0)
        return {};

    const double dim = std::min(w, h);
    const double m   = dim * 0.22;
    const double lw  = std::clamp(dim * 0.12, 0.8, 2.2);

    std::string ops;
    ops += "q\n";
    switch (style) {
    case check_style_t::circle: {
        // Filled vector disc matching ZapfDingbats (l) inside radio/bubble fields.
        const double cx = w * 0.5;
        const double cy = h * 0.5;
        const double r  = dim * 0.36;
        const double k  = r * 0.5522847498;
        ops += "0 g\n";
        ops += format_real(cx + r) + " " + format_real(cy) + " m\n";
        ops += format_real(cx + r) + " " + format_real(cy + k) + " " +
               format_real(cx + k) + " " + format_real(cy + r) + " " +
               format_real(cx)     + " " + format_real(cy + r) + " c\n";
        ops += format_real(cx - k) + " " + format_real(cy + r) + " " +
               format_real(cx - r) + " " + format_real(cy + k) + " " +
               format_real(cx - r) + " " + format_real(cy)     + " c\n";
        ops += format_real(cx - r) + " " + format_real(cy - k) + " " +
               format_real(cx - k) + " " + format_real(cy - r) + " " +
               format_real(cx)     + " " + format_real(cy - r) + " c\n";
        ops += format_real(cx + k) + " " + format_real(cy - r) + " " +
               format_real(cx + r) + " " + format_real(cy - k) + " " +
               format_real(cx + r) + " " + format_real(cy)     + " c\n";
        ops += "f\n";
        break;
    }
    case check_style_t::cross: {
        ops += "0 G\n";
        ops += format_real(lw) + " w 1 J 1 j\n";
        ops += format_real(m) + " " + format_real(m) + " m " +
               format_real(w - m) + " " + format_real(h - m) + " l " +
               format_real(m) + " " + format_real(h - m) + " m " +
               format_real(w - m) + " " + format_real(m) + " l S\n";
        break;
    }
    case check_style_t::square: {
        ops += "0 g\n";
        ops += format_real(m) + " " + format_real(m) + " " +
               format_real(w - 2.0 * m) + " " + format_real(h - 2.0 * m) +
               " re f\n";
        break;
    }
    case check_style_t::checkmark:
    default: {
        ops += "0 G\n";
        ops += format_real(lw) + " w 1 J 1 j\n";
        // Draw a crisp checkmark: (m, 0.5h) -> (0.42w, m) -> (w-m, h-m)
        ops += format_real(m) + " " + format_real(h * 0.50) + " m " +
               format_real(w * 0.42) + " " + format_real(m) + " l " +
               format_real(w - m) + " " + format_real(h - m) + " l S\n";
        break;
    }
    }
    ops += "Q\n";
    return ops;
}

bool
is_unembedded_zapf_dingbats_font(model::doc_t &doc, const ast::obj_t &font_obj)
{
    const auto *fd = model::resolve_if< ast::dict_t >(doc, font_obj);
    if (!fd)
        return false;
    const auto *bf = model::resolve_if< ast::name_t >(doc, *fd, "/BaseFont");
    if (!bf || *bf != "/ZapfDingbats")
        return false;
    if (const auto *desc = model::resolve_if< ast::dict_t >(doc, *fd, "/FontDescriptor")) {
        if (ast::lookup(*desc, "/FontFile") ||
            ast::lookup(*desc, "/FontFile2") ||
            ast::lookup(*desc, "/FontFile3"))
            return false;
    }
    return true;
}

bool
stream_uses_unembedded_zapf_dingbats(model::doc_t &doc, const ast::dict_t &sdict)
{
    const auto *res = model::resolve_if< ast::dict_t >(doc, sdict, "/Resources");
    if (!res)
        return false;
    const auto *fonts = model::resolve_if< ast::dict_t >(doc, *res, "/Font");
    if (!fonts || fonts->empty())
        return false;
    bool saw_zadb = false;
    for (const auto &[_, fval] : *fonts) {
        if (!is_unembedded_zapf_dingbats_font(doc, fval))
            return false;
        saw_zadb = true;
    }
    return saw_zadb;
}

// True when a button widget's existing /AP /N stream(s) rely on unembedded
// /BaseFont /ZapfDingbats (which renders literally as "4" or "l" when URW/
// gsfonts is absent).  Custom vector /AP /N streams return false.
bool
ap_uses_unembedded_zapf_dingbats(model::doc_t &doc, const ast::dict_t *widget_dict)
{
    if (!widget_dict)
        return false;
    const auto *ap = model::resolve_if< ast::dict_t >(doc, *widget_dict, "/AP");
    if (!ap)
        return false;
    const ast::obj_t *n = ast::lookup(*ap, "/N");
    if (!n)
        return false;
    if (const auto sv = model::resolve_stream(doc, *n); sv.has_value() && sv->dict)
        return stream_uses_unembedded_zapf_dingbats(doc, *sv->dict);
    if (const auto *nd = model::resolve_if< ast::dict_t >(doc, *n)) {
        for (const auto &[k, v] : *nd) {
            if (k == "/Off")
                continue;
            if (const auto sv = model::resolve_stream(doc, v); sv.has_value() && sv->dict) {
                if (stream_uses_unembedded_zapf_dingbats(doc, *sv->dict))
                    return true;
            }
        }
    }
    return false;
}

bool
is_reusable_dr_font(model::doc_t &doc, const ast::obj_t &font_obj)
{
    const auto *fd = model::resolve_if< ast::dict_t >(doc, font_obj);
    if (!fd)
        return false;
    const auto *sub = model::resolve_if< ast::name_t >(doc, *fd, "/Subtype");
    if (!sub || *sub != "/Type1")
        return false;
    if (const auto *bf = model::resolve_if< ast::name_t >(doc, *fd, "/BaseFont")) {
        // Subset fonts carry a 6-letter prefix + '+' (e.g. /ABCDEF+Helvetica);
        // avoid reusing subsets since they may lack glyphs for filled text.
        if (bf->size() > 8 && (*bf)[7] == '+')
            return false;
    }
    return true;
}

bool
parse_checkbox_bool(std::string_view val)
{
    const std::string lo = lower_ascii(val);
    if (lo.empty() || lo == "0" || lo == "false" || lo == "no" ||
        lo == "off" || lo == "/off")
        return false;
    return true;
}

ast::name_t
ensure_leading_slash(std::string_view s)
{
    if (s.empty())
        return ast::name_t("/Off");
    if (s.front() == '/')
        return ast::name_t(s.begin(), s.end());
    std::string out = "/";
    out.append(s.data(), s.size());
    return ast::name_t(std::move(out));
}

} // namespace

da_spec_t
parse_da(std::string_view da)
{
    da_spec_t spec;
    if (da.empty())
        return spec;

    std::vector< content::op_t > ops;
    content::parse(da.data(), da.data() + da.size(), ops);
    for (const auto &op : ops) {
        if (op.op == "Tf" && op.operands.size() >= 2) {
            if (const auto *fn = ast::get_if< ast::name_t >(op.operands[0]))
                spec.font_name = *fn;
            spec.font_size = op_num(op.operands[1]);
        } else if ((op.op == "g" || op.op == "G") && op.operands.size() >= 1) {
            spec.color_ops = format_real(op_num(op.operands[0])) + " " + op.op;
        } else if ((op.op == "rg" || op.op == "RG") && op.operands.size() >= 3) {
            spec.color_ops = format_real(op_num(op.operands[0])) + " " +
                             format_real(op_num(op.operands[1])) + " " +
                             format_real(op_num(op.operands[2])) + " " + op.op;
        } else if ((op.op == "k" || op.op == "K") && op.operands.size() >= 4) {
            spec.color_ops = format_real(op_num(op.operands[0])) + " " +
                             format_real(op_num(op.operands[1])) + " " +
                             format_real(op_num(op.operands[2])) + " " +
                             format_real(op_num(op.operands[3])) + " " + op.op;
        }
    }
    return spec;
}

ast::name_t
resolve_base14_font(const ast::name_t &alias)
{
    const std::string lo = lower_ascii(alias);
    if (lo.find("cour") != std::string::npos || lo.find("mono") != std::string::npos) {
        if (lo.find("bold") != std::string::npos || lo.find("bo") != std::string::npos)
            return ast::name_t("/Courier-Bold");
        return ast::name_t("/Courier");
    }
    if (lo.find("times") != std::string::npos || lo.find("tiro") != std::string::npos ||
        lo.find("tibo") != std::string::npos) {
        if (lo.find("bold") != std::string::npos || lo.find("tibo") != std::string::npos)
            return ast::name_t("/Times-Bold");
        return ast::name_t("/Times-Roman");
    }
    if (lo.find("zadb") != std::string::npos || lo.find("dingbat") != std::string::npos)
        return ast::name_t("/ZapfDingbats");
    if (lo.find("bold") != std::string::npos || lo.find("hebo") != std::string::npos ||
        lo == "/helvb")
        return ast::name_t("/Helvetica-Bold");
    return ast::name_t("/Helvetica");
}

ast::dict_t
make_base14_font_dict(const ast::name_t &base_font)
{
    ast::dict_t d;
    ast::value(d, "/Type")     = ast::obj_t(ast::name_t("/Font"));
    ast::value(d, "/Subtype")  = ast::obj_t(ast::name_t("/Type1"));
    ast::value(d, "/BaseFont") = ast::obj_t(base_font);
    if (base_font != "/ZapfDingbats" && base_font != "/Symbol")
        ast::value(d, "/Encoding") = ast::obj_t(ast::name_t("/WinAnsiEncoding"));
    return d;
}

std::pair< ast::dict_t, std::string >
synthesize_text_ap(model::doc_t &doc,
                   const model::rect_t &rect,
                   std::string_view text,
                   std::string_view da_str,
                   int q, int ff, int max_len,
                   const ast::dict_t *dr)
{
    const double w = std::abs(rect.x2 - rect.x1);
    const double h = std::abs(rect.y2 - rect.y1);

    const da_spec_t da = parse_da(da_str);
    const ast::name_t font_key = da.font_name.empty() ? ast::name_t("/Helv")
                                                      : da.font_name;
    ast::name_t base_font = resolve_base14_font(font_key);

    ast::dict_t font_res;
    bool reused_dr = false;
    if (dr) {
        if (const auto *dr_fonts = model::resolve_if< ast::dict_t >(doc, *dr, "/Font")) {
            if (const ast::obj_t *f_entry = ast::lookup(*dr_fonts, font_key);
                f_entry && is_reusable_dr_font(doc, *f_entry)) {
                ast::value(font_res, font_key) = *f_entry;
                if (const auto *fd = model::resolve_if< ast::dict_t >(doc, *f_entry)) {
                    if (const auto *bf = model::resolve_if< ast::name_t >(doc, *fd, "/BaseFont"))
                        base_font = *bf;
                }
                reused_dr = true;
            }
        }
    }
    if (!reused_dr)
        ast::value(font_res, font_key) = ast::obj_t(make_base14_font_dict(base_font));

    ast::dict_t res;
    ast::value(res, "/Font") = ast::obj_t(std::move(font_res));

    ast::dict_t form;
    ast::value(form, "/Type")      = ast::obj_t(ast::name_t("/XObject"));
    ast::value(form, "/Subtype")   = ast::obj_t(ast::name_t("/Form"));
    ast::value(form, "/FormType")  = ast::obj_t(1);
    ast::value(form, "/BBox")      = ast::obj_t(ast::array_t{ 0.0, 0.0, w, h });
    ast::value(form, "/Resources") = ast::obj_t(std::move(res));

    std::string stream = "/Tx BMC\nq\n";
    if (w > 2.0 && h > 2.0) {
        stream += "1 1 " + format_real(w - 2.0) + " " + format_real(h - 2.0) +
                  " re W n\n";
    }
    stream += build_text_ops(w, h, text, font_key, base_font,
                             da.font_size, da.color_ops, q, ff, max_len);
    stream += "Q\nEMC\n";

    return { std::move(form), std::move(stream) };
}

check_style_t
check_style_from_mk_ca(std::string_view mk_ca)
{
    if (mk_ca == "l")
        return check_style_t::circle;
    if (mk_ca == "8")
        return check_style_t::cross;
    if (mk_ca == "n")
        return check_style_t::square;
    return check_style_t::checkmark;
}

std::pair< ast::dict_t, std::string >
synthesize_check_ap(const model::rect_t &rect, bool checked,
                    check_style_t style)
{
    const double w = std::abs(rect.x2 - rect.x1);
    const double h = std::abs(rect.y2 - rect.y1);

    ast::dict_t form;
    ast::value(form, "/Type")     = ast::obj_t(ast::name_t("/XObject"));
    ast::value(form, "/Subtype")  = ast::obj_t(ast::name_t("/Form"));
    ast::value(form, "/FormType") = ast::obj_t(1);
    ast::value(form, "/BBox")     = ast::obj_t(ast::array_t{ 0.0, 0.0, w, h });

    std::string stream = checked ? build_check_ops(w, h, style) : std::string{};
    return { std::move(form), std::move(stream) };
}

bool
stamp_page(model::doc_t &doc, writer_t &writer,
           const model::page_t &page,
           const std::vector< stamp_t > &stamps)
{
    if (page.ref.num <= 0 || stamps.empty())
        return false;

    ast::dict_t *pdict = writer.edit_dict(page.ref);
    if (!pdict)
        return false;

    // Collect distinct Base-14 fonts needed for the stamps.
    std::unordered_map< std::string, ast::name_t > base_to_key;
    std::vector< std::pair< ast::name_t, ast::name_t > > added_fonts;

    auto key_for = [&](const ast::name_t &alias) -> std::pair< ast::name_t, ast::name_t > {
        const ast::name_t bf = resolve_base14_font(alias);
        if (const auto it = base_to_key.find(std::string(bf)); it != base_to_key.end())
            return { it->second, bf };
        ast::name_t fk("/YpdfF" + std::to_string(added_fonts.size() + 1));
        base_to_key[std::string(bf)] = fk;
        added_fonts.emplace_back(fk, bf);
        return { fk, bf };
    };

    // Build stamp content stream (prefixed with Q to match prepended q).
    std::string body = "Q\nq\n";
    for (const auto &st : stamps) {
        const double x1 = std::min(st.rect.x1, st.rect.x2);
        const double y1 = std::min(st.rect.y1, st.rect.y2);
        const double w  = std::abs(st.rect.x2 - st.rect.x1);
        const double h  = std::abs(st.rect.y2 - st.rect.y1);
        if (w <= 0.0 || h <= 0.0)
            continue;

        body += "q\n";
        body += "1 0 0 1 " + format_real(x1) + " " + format_real(y1) + " cm\n";
        body += "0 0 " + format_real(w) + " " + format_real(h) + " re W n\n";
        if (st.is_check) {
            if (st.checked)
                body += build_check_ops(w, h, st.check_style);
        } else {
            auto [fk, bf] = key_for(st.font_name);
            body += build_text_ops(w, h, st.text, fk, bf,
                                   st.font_size, st.color_ops,
                                   st.q, st.ff, st.max_len);
        }
        body += "Q\n";
    }
    body += "Q\n";

    // Merge added fonts into page's /Resources /Font (handling inherited or
    // indirect /Resources and /Font cleanly).
    if (!added_fonts.empty()) {
        ast::dict_t res_copy;
        if (const ast::obj_t *r_entry = ast::lookup(*pdict, "/Resources")) {
            if (const auto *rd = model::resolve_if< ast::dict_t >(doc, *r_entry))
                res_copy = *rd;
        } else if (page.resources) {
            res_copy = *page.resources;
        }

        ast::dict_t fonts_copy;
        if (const ast::obj_t *f_entry = ast::lookup(res_copy, "/Font")) {
            if (const auto *fd = model::resolve_if< ast::dict_t >(doc, *f_entry))
                fonts_copy = *fd;
        }
        for (const auto &[fk, bf] : added_fonts)
            ast::value(fonts_copy, fk) = ast::obj_t(make_base14_font_dict(bf));

        ast::value(res_copy, "/Font") = ast::obj_t(std::move(fonts_copy));
        ast::value(*pdict, "/Resources") = ast::obj_t(std::move(res_copy));
    }

    // Wrap existing /Contents between a prepended "q\n" stream and our stamp
    // stream (which closes with "Q\n") so any unbalanced CTM in the base page
    // cannot shift the stamped coordinates.
    const ast::ref_t q_ref = writer.add_stream(ast::dict_t{}, "q\n");
    const ast::ref_t stamp_ref = writer.add_stream(ast::dict_t{}, std::move(body));

    ast::array_t new_contents;
    new_contents.emplace_back(q_ref);

    if (const ast::obj_t *c_entry = ast::lookup(*pdict, "/Contents")) {
        if (const auto *arr = model::resolve_if< ast::array_t >(doc, *c_entry)) {
            for (const auto &e : *arr)
                new_contents.push_back(e);
        } else if (ast::is< ast::ref_t >(*c_entry)) {
            new_contents.push_back(*c_entry);
        }
    }
    new_contents.emplace_back(stamp_ref);
    ast::value(*pdict, "/Contents") = ast::obj_t(std::move(new_contents));

    return true;
}

std::size_t
fill_form(model::doc_t &doc, writer_t &writer,
          const std::unordered_map< std::string, std::string > &values,
          const fill_options_t &opts)
{
    const auto page_list = model::pages(doc);
    const auto af = model::acroform(doc, page_list);

    // Strip /Root /Perms if requested.
    const ast::ref_t *root_ref = ast::get_if< ast::ref_t >(doc.trailer, "/Root");
    if (opts.strip_perms && root_ref && af.has_perms) {
        if (ast::dict_t *root = writer.edit_dict(*root_ref))
            erase_key(*root, "/Perms");
    }

    // Strip /AcroForm /XFA and clear /NeedAppearances when modifying form.
    auto edit_acroform_dict = [&]() -> ast::dict_t * {
        if (af.ref.num > 0)
            return writer.edit_dict(af.ref);
        if (root_ref) {
            if (ast::dict_t *root = writer.edit_dict(*root_ref))
                return ast::get_if< ast::dict_t >(*root, "/AcroForm");
        }
        return nullptr;
    };

    if (af.dict && (opts.strip_xfa || opts.synthesize_ap)) {
        if (ast::dict_t *afd = edit_acroform_dict()) {
            if (opts.strip_xfa)
                erase_key(*afd, "/XFA");
            if (opts.synthesize_ap)
                erase_key(*afd, "/NeedAppearances");
        }
    }

    std::size_t updated = 0;
    std::unordered_map< int, std::vector< stamp_t > > page_stamps;
    std::unordered_set< int > flattened_widgets;

    for (const auto &f : af.fields) {
        const auto vit = values.find(f.name);
        if (vit == values.end())
            continue;
        if (f.ft == "/Btn" && (f.ff & kFfPushbtn))
            continue;

        const std::string &val = vit->second;

        if (opts.flatten && f.page >= 0 && f.rect) {
            stamp_t st;
            st.rect = *f.rect;
            if (f.ft == "/Btn") {
                st.is_check = true;
                st.check_style = check_style_from_mk_ca(f.mk_ca);
                if (f.ff & kFfRadio) {
                    const ast::name_t target = ensure_leading_slash(val);
                    st.checked = (target != "/Off") &&
                                 (std::find(f.on_states.begin(), f.on_states.end(), target) !=
                                      f.on_states.end() ||
                                  f.as == target);
                } else {
                    st.checked = parse_checkbox_bool(val);
                }
            } else {
                const da_spec_t da = parse_da(f.da);
                st.text      = val;
                st.font_name = da.font_name;
                st.font_size = da.font_size;
                st.color_ops = da.color_ops;
                st.q         = f.q;
                st.ff        = f.ff;
                st.max_len   = f.max_len;
            }
            page_stamps[f.page].push_back(std::move(st));
            if (f.ref.num > 0)
                flattened_widgets.insert(f.ref.num);
            ++updated;
            continue;
        }

        // Non-flattened AcroForm update: mutate /V, /AS, and synthesize /AP /N.
        if (f.ft == "/Btn") {
            const bool is_radio = (f.ff & kFfRadio) != 0;
            ast::name_t field_state("/Off");
            ast::name_t widget_state("/Off");
            bool checked = false;

            if (is_radio) {
                field_state = ensure_leading_slash(val);
                const bool matches =
                    (field_state != "/Off") &&
                    (std::find(f.on_states.begin(), f.on_states.end(), field_state) !=
                         f.on_states.end() ||
                     f.as == field_state);
                widget_state = matches ? field_state : ast::name_t("/Off");
                checked = matches;
            } else {
                checked = parse_checkbox_bool(val);
                ast::name_t on_name("/Yes");
                if (!val.empty() && val.front() == '/' && val != "/Off" &&
                    std::find(f.on_states.begin(), f.on_states.end(), val) !=
                        f.on_states.end()) {
                    on_name = ast::name_t(val);
                } else if (!f.on_states.empty()) {
                    on_name = f.on_states.front();
                }
                field_state = checked ? on_name : ast::name_t("/Off");
                widget_state = field_state;
            }

            if (f.field_ref.num > 0) {
                if (ast::dict_t *fd = writer.edit_dict(f.field_ref))
                    ast::value(*fd, "/V") = ast::obj_t(field_state);
            }
            if (f.ref.num > 0) {
                if (ast::dict_t *wd = writer.edit_dict(f.ref)) {
                    ast::value(*wd, "/AS") = ast::obj_t(widget_state);
                    if (f.ref.num == f.field_ref.num)
                        ast::value(*wd, "/V") = ast::obj_t(field_state);

                    // Synthesize vector /AP /N when widget has no pre-built
                    // appearance or relies on unembedded /ZapfDingbats.
                    if (opts.synthesize_ap && f.rect &&
                        (!f.has_ap || ap_uses_unembedded_zapf_dingbats(doc, f.dict))) {
                        const check_style_t style = check_style_from_mk_ca(f.mk_ca);
                        std::vector< ast::name_t > on_keys = f.on_states;
                        if (widget_state != "/Off" &&
                            std::find(on_keys.begin(), on_keys.end(), widget_state) ==
                                on_keys.end()) {
                            on_keys.push_back(widget_state);
                        }
                        if (on_keys.empty())
                            on_keys.emplace_back("/Yes");

                        auto [on_d, on_s] = synthesize_check_ap(*f.rect, true, style);
                        auto [off_d, off_s] = synthesize_check_ap(*f.rect, false, style);
                        const ast::ref_t on_ref = writer.add_stream(std::move(on_d), std::move(on_s));
                        const ast::ref_t off_ref = writer.add_stream(std::move(off_d), std::move(off_s));

                        ast::dict_t n_dict;
                        for (const auto &k : on_keys)
                            ast::value(n_dict, k) = ast::obj_t(on_ref);
                        ast::value(n_dict, "/Off") = ast::obj_t(off_ref);
                        ast::dict_t ap_dict;
                        ast::value(ap_dict, "/N") = ast::obj_t(std::move(n_dict));
                        ast::value(*wd, "/AP") = ast::obj_t(std::move(ap_dict));
                    }
                }
            }
            ++updated;
            continue;
        }

        // Text / Choice field: update /V and synthesize /AP /N Form XObject.
        const ast::string_t encoded = encode_text_string(val);
        if (f.field_ref.num > 0) {
            if (ast::dict_t *fd = writer.edit_dict(f.field_ref))
                ast::value(*fd, "/V") = ast::obj_t(encoded);
        }
        if (f.ref.num > 0) {
            if (ast::dict_t *wd = writer.edit_dict(f.ref)) {
                if (f.ref.num == f.field_ref.num)
                    ast::value(*wd, "/V") = ast::obj_t(encoded);

                if (opts.synthesize_ap && f.rect) {
                    auto [ap_d, ap_s] = synthesize_text_ap(
                        doc, *f.rect, val, f.da, f.q, f.ff, f.max_len, af.dr);
                    const ast::ref_t ap_ref =
                        writer.add_stream(std::move(ap_d), std::move(ap_s));
                    ast::dict_t ap_dict;
                    ast::value(ap_dict, "/N") = ast::obj_t(ap_ref);
                    ast::value(*wd, "/AP") = ast::obj_t(std::move(ap_dict));
                }
            }
        }
        ++updated;
    }

    // Apply flattening stamps and detach flattened widget annotations.
    if (opts.flatten && !page_stamps.empty()) {
        for (const auto &[pidx, stamps] : page_stamps) {
            if (pidx < 0 || size_t(pidx) >= page_list.size())
                continue;
            const auto &page = page_list[size_t(pidx)];
            stamp_page(doc, writer, page, stamps);

            if (ast::dict_t *pdict = writer.edit_dict(page.ref)) {
                if (const ast::obj_t *ae = ast::lookup(*pdict, "/Annots")) {
                    if (const auto *annots = model::resolve_if< ast::array_t >(doc, *ae)) {
                        ast::array_t kept;
                        for (const auto &a : *annots) {
                            if (const auto *r = ast::get_if< ast::ref_t >(a);
                                r && flattened_widgets.count(r->num))
                                continue;
                            kept.push_back(a);
                        }
                        if (kept.empty())
                            erase_key(*pdict, "/Annots");
                        else
                            ast::value(*pdict, "/Annots") = ast::obj_t(std::move(kept));
                    }
                }
            }
        }

        if (ast::dict_t *afd = edit_acroform_dict()) {
            if (const ast::obj_t *fe = ast::lookup(*afd, "/Fields")) {
                if (const auto *fields = model::resolve_if< ast::array_t >(doc, *fe)) {
                    ast::array_t kept;
                    for (const auto &e : *fields) {
                        if (const auto *r = ast::get_if< ast::ref_t >(e);
                            r && flattened_widgets.count(r->num))
                            continue;
                        kept.push_back(e);
                    }
                    ast::value(*afd, "/Fields") = ast::obj_t(std::move(kept));
                }
            }
        }
    }

    return updated;
}

} // namespace ypdf::write
