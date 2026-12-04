// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include "image.hh"

#include <ypdf/parser/ast/string.hh>
#include <ypdf/stream/decode.hh>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace ypdf::render {

namespace ast   = ypdf::parser::ast;
namespace model = ypdf::model;

namespace {

enum class cs_kind_t { gray, rgb, cmyk, lab, indexed };

struct color_space_t
{
    cs_kind_t             kind = cs_kind_t::gray;
    int                   ncomp = 1;
    // CIE Lab parameters (/WhitePoint, /Range):
    double                lab_wp[3]    = { 0.9642, 1.0, 0.8249 };
    double                lab_range[4] = { -100.0, 100.0, -100.0, 100.0 };
    // Indexed color space state:
    cs_kind_t             base_kind = cs_kind_t::rgb;
    int                   base_ncomp = 3;
    int                   hival = 255;
    std::string           palette;
};

const ast::obj_t *
lookup2(model::doc_t &doc, const ast::dict_t &d, const char *a, const char *b)
{
    if (const ast::obj_t *v = model::resolve(doc, d, a))
        return v;
    return model::resolve(doc, d, b);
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

uint8_t
to_u8(double v)
{
    return uint8_t(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
}

uint32_t
pack_argb32(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    // Cairo ARGB32 uses premultiplied alpha.
    const uint32_t rp = (uint32_t(r) * a + 127u) / 255u;
    const uint32_t gp = (uint32_t(g) * a + 127u) / 255u;
    const uint32_t bp = (uint32_t(b) * a + 127u) / 255u;
    return (uint32_t(a) << 24) | (rp << 16) | (gp << 8) | bp;
}

std::string
decode_bytes(model::doc_t &doc, const ast::dict_t &dict,
             const ast::stream_t &raw)
{
    const auto resolver = [&doc](const ast::ref_t &r) {
        return &model::fetch(doc, r);
    };
    std::string in(raw.begin(), raw.end());
    return ypdf::stream::decode(dict, in, resolver).value_or(std::string{});
}

// Resolve a PDF /ColorSpace object (name or array, including inline-image
// abbreviations /G, /RGB, /CMYK, /I and page /Resources /ColorSpace names).
bool
resolve_cs(model::doc_t &doc, const ast::obj_t &obj,
           const ast::dict_t *resources, color_space_t &out, int depth = 0)
{
    if (depth > 4)
        return false;

    const ast::obj_t *v = model::resolve(doc, obj);
    if (!v)
        return false;

    if (const auto *n = ast::get_if< ast::name_t >(*v)) {
        if (*n == "/DeviceGray" || *n == "/G" || *n == "/CalGray") {
            out.kind = cs_kind_t::gray;
            out.ncomp = 1;
            return true;
        }
        if (*n == "/DeviceRGB" || *n == "/RGB" || *n == "/CalRGB") {
            out.kind = cs_kind_t::rgb;
            out.ncomp = 3;
            return true;
        }
        if (*n == "/DeviceCMYK" || *n == "/CMYK") {
            out.kind = cs_kind_t::cmyk;
            out.ncomp = 4;
            return true;
        }
        // Resource lookup: /Resources -> /ColorSpace -> name.
        if (resources) {
            if (const auto *cs_dict =
                    model::resolve_if< ast::dict_t >(doc, *resources, "/ColorSpace")) {
                if (const ast::obj_t *entry = ast::lookup(*cs_dict, *n))
                    return resolve_cs(doc, *entry, resources, out, depth + 1);
            }
        }
        return false;
    }

    const auto *arr = ast::get_if< ast::array_t >(*v);
    if (!arr || arr->empty())
        return false;

    const auto *tag = model::resolve_if< ast::name_t >(doc, (*arr)[0]);
    if (!tag)
        return false;

    if (*tag == "/DeviceGray" || *tag == "/CalGray") {
        out.kind = cs_kind_t::gray;
        out.ncomp = 1;
        return true;
    }
    if (*tag == "/DeviceRGB" || *tag == "/CalRGB") {
        out.kind = cs_kind_t::rgb;
        out.ncomp = 3;
        return true;
    }
    if (*tag == "/DeviceCMYK") {
        out.kind = cs_kind_t::cmyk;
        out.ncomp = 4;
        return true;
    }
    if (*tag == "/Lab" && arr->size() >= 2) {
        out.kind = cs_kind_t::lab;
        out.ncomp = 3;
        if (const auto *ld = model::resolve_if< ast::dict_t >(doc, (*arr)[1])) {
            if (const auto *wp = model::resolve_if< ast::array_t >(doc, *ld, "/WhitePoint");
                wp && wp->size() >= 3) {
                for (int i = 0; i < 3; ++i)
                    if (const ast::obj_t *v = model::resolve(doc, (*wp)[size_t(i)]))
                        out.lab_wp[i] = as_num(*v, out.lab_wp[i]);
            }
            if (const auto *rg = model::resolve_if< ast::array_t >(doc, *ld, "/Range");
                rg && rg->size() >= 4) {
                for (int i = 0; i < 4; ++i)
                    if (const ast::obj_t *v = model::resolve(doc, (*rg)[size_t(i)]))
                        out.lab_range[i] = as_num(*v, out.lab_range[i]);
            }
        }
        return true;
    }
    if (*tag == "/ICCBased" && arr->size() >= 2) {
        if (const auto sv = model::resolve_stream(doc, (*arr)[1])) {
            const int *nc = model::resolve_if< int >(doc, *sv->dict, "/N");
            if (nc && *nc == 1) { out.kind = cs_kind_t::gray; out.ncomp = 1; return true; }
            if (nc && *nc == 3) { out.kind = cs_kind_t::rgb;  out.ncomp = 3; return true; }
            if (nc && *nc == 4) { out.kind = cs_kind_t::cmyk; out.ncomp = 4; return true; }
        }
        return false;
    }
    if (*tag == "/Separation" && arr->size() >= 3) {
        // Approximate 1-component tint as grayscale (1 - tint).
        out.kind = cs_kind_t::gray;
        out.ncomp = 1;
        return true;
    }
    if ((*tag == "/Indexed" || *tag == "/I") && arr->size() >= 4) {
        color_space_t base;
        if (!resolve_cs(doc, (*arr)[1], resources, base, depth + 1))
            return false;
        if (base.kind == cs_kind_t::indexed)
            return false;

        const ast::obj_t *hv = model::resolve(doc, (*arr)[2]);
        if (!hv)
            return false;
        const int hival = std::clamp(int(as_num(*hv, 255.0)), 0, 255);

        std::string pal;
        if (const auto sv = model::resolve_stream(doc, (*arr)[3])) {
            pal = decode_bytes(doc, *sv->dict, *sv->data);
        } else if (const auto *s = model::resolve_if< ast::string_t >(doc, (*arr)[3])) {
            pal = ast::decode_string(*s);
        } else {
            return false;
        }

        out.kind       = cs_kind_t::indexed;
        out.ncomp      = 1;
        out.base_kind  = base.kind;
        out.base_ncomp = base.ncomp;
        for (int i = 0; i < 3; ++i) out.lab_wp[i] = base.lab_wp[i];
        for (int i = 0; i < 4; ++i) out.lab_range[i] = base.lab_range[i];
        out.hival      = hival;
        out.palette    = std::move(pal);
        return true;
    }

    return false;
}

// Read one MSB-first bpc-bit sample (1 <= bpc <= 16) from a byte-aligned scanline.
uint32_t
read_sample(const uint8_t *row, size_t sample_idx, int bpc)
{
    if (bpc == 8)
        return row[sample_idx];
    if (bpc == 16)
        return (uint32_t(row[sample_idx * 2]) << 8) | row[sample_idx * 2 + 1];

    const size_t bit_pos  = sample_idx * size_t(bpc);
    const size_t byte_idx = bit_pos >> 3;
    const int    bit_off  = int(bit_pos & 7u);

    int bits = 8 - bit_off;
    uint32_t acc = row[byte_idx] & ((1u << bits) - 1u);
    size_t next = byte_idx + 1;

    while (bits < bpc) {
        acc = (acc << 8) | row[next++];
        bits += 8;
    }

    return acc >> (bits - bpc);
}

void
lab_to_rgb(double L, double a, double b, const double wp[3],
           uint8_t &out_r, uint8_t &out_g, uint8_t &out_b)
{
    auto g = [](double x) {
        return (x >= 6.0 / 29.0) ? (x * x * x)
                                 : (108.0 / 841.0) * (x - 4.0 / 29.0);
    };
    const double M = (L + 16.0) / 116.0;
    double X = wp[0] * g(M + a / 500.0);
    double Y = wp[1] * g(M);
    double Z = wp[2] * g(M - b / 200.0);

    // Bradford chromatic adaptation D50 -> D65 when white point is D50-like.
    if (wp[2] < 0.95) {
        const double x65 =  0.9555766 * X - 0.0230393 * Y + 0.0631636 * Z;
        const double y65 = -0.0282895 * X + 1.0099416 * Y + 0.0210077 * Z;
        const double z65 =  0.0122982 * X - 0.0204830 * Y + 1.3299098 * Z;
        X = x65; Y = y65; Z = z65;
    }

    auto gamma = [](double u) {
        u = std::clamp(u, 0.0, 1.0);
        return (u <= 0.0031308) ? 12.92 * u
                                : 1.055 * std::pow(u, 1.0 / 2.4) - 0.055;
    };
    const double rl =  3.2406 * X - 1.5372 * Y - 0.4986 * Z;
    const double gl = -0.9689 * X + 1.8758 * Y + 0.0415 * Z;
    const double bl =  0.0557 * X - 0.2040 * Y + 1.0570 * Z;
    out_r = to_u8(gamma(rl));
    out_g = to_u8(gamma(gl));
    out_b = to_u8(gamma(bl));
}

void
components_to_rgb(cs_kind_t kind, const color_space_t &cs, const double *c,
                  uint8_t &r, uint8_t &g, uint8_t &b)
{
    switch (kind) {
    case cs_kind_t::gray: {
        const uint8_t v = to_u8(c[0]);
        r = g = b = v;
    } break;
    case cs_kind_t::rgb:
        r = to_u8(c[0]);
        g = to_u8(c[1]);
        b = to_u8(c[2]);
        break;
    case cs_kind_t::cmyk: {
        const double k = std::clamp(c[3], 0.0, 1.0);
        r = to_u8((1.0 - std::clamp(c[0], 0.0, 1.0)) * (1.0 - k));
        g = to_u8((1.0 - std::clamp(c[1], 0.0, 1.0)) * (1.0 - k));
        b = to_u8((1.0 - std::clamp(c[2], 0.0, 1.0)) * (1.0 - k));
    } break;
    case cs_kind_t::lab:
        lab_to_rgb(c[0], c[1], c[2], cs.lab_wp, r, g, b);
        break;
    default:
        r = g = b = 0;
        break;
    }
}

struct gray_mask_t
{
    int width = 0, height = 0;
    std::vector< uint8_t > alpha;
};

gray_mask_t
decode_smask(model::doc_t &doc, const ast::dict_t &dict)
{
    gray_mask_t out;
    const ast::obj_t *sm = ast::lookup(dict, "/SMask");
    if (!sm)
        return out;

    const auto sv = model::resolve_stream(doc, *sm);
    if (!sv)
        return out;

    const ast::obj_t *wo = model::resolve(doc, *sv->dict, "/Width");
    const ast::obj_t *ho = model::resolve(doc, *sv->dict, "/Height");
    if (!wo || !ho)
        return out;

    const int w = int(as_num(*wo));
    const int h = int(as_num(*ho));
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
        return out;

    int bpc = 8;
    if (const ast::obj_t *bo = model::resolve(doc, *sv->dict, "/BitsPerComponent"))
        bpc = int(as_num(*bo, 8.0));
    if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)
        return out;

    const std::string data = decode_bytes(doc, *sv->dict, *sv->data);
    const size_t row_bytes = (size_t(w) * size_t(bpc) + 7u) / 8u;
    if (data.size() < row_bytes * size_t(h))
        return out;

    double dmin = 0.0, dmax = 1.0;
    if (const auto *dec = model::resolve_if< ast::array_t >(doc, *sv->dict, "/Decode");
        dec && dec->size() >= 2) {
        if (const ast::obj_t *a = model::resolve(doc, (*dec)[0])) dmin = as_num(*a, 0.0);
        if (const ast::obj_t *b = model::resolve(doc, (*dec)[1])) dmax = as_num(*b, 1.0);
    }

    const double max_sample = double((1u << bpc) - 1u);
    out.width  = w;
    out.height = h;
    out.alpha.resize(size_t(w) * size_t(h));

    for (int y = 0; y < h; ++y) {
        const auto *row =
            reinterpret_cast< const uint8_t * >(data.data() + size_t(y) * row_bytes);
        for (int x = 0; x < w; ++x) {
            const double t = double(read_sample(row, size_t(x), bpc)) / max_sample;
            out.alpha[size_t(y) * size_t(w) + size_t(x)] = to_u8(dmin + t * (dmax - dmin));
        }
    }

    return out;
}

} // namespace

surface_t
decode_image(model::doc_t &doc, const ast::dict_t &dict,
             const ast::stream_t &raw, const ast::dict_t *resources,
             const rgba_color_t &fill_color)
{
    const ast::obj_t *wo = lookup2(doc, dict, "/Width", "/W");
    const ast::obj_t *ho = lookup2(doc, dict, "/Height", "/H");
    if (!wo || !ho)
        return {};

    const int w = int(as_num(*wo));
    const int h = int(as_num(*ho));
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
        return {};

    bool is_mask = false;
    if (const ast::obj_t *im = lookup2(doc, dict, "/ImageMask", "/IM"))
        if (const bool *b = ast::get_if< bool >(*im))
            is_mask = *b;

    const ast::obj_t *bo  = lookup2(doc, dict, "/BitsPerComponent", "/BPC");
    const ast::obj_t *cso = lookup2(doc, dict, "/ColorSpace", "/CS");

    int bpc = is_mask ? 1 : 8;
    if (bo)
        bpc = int(as_num(*bo, double(bpc)));
    if (bpc < 1 || bpc > 16)
        return {};

    color_space_t cs;
    if (is_mask) {
        cs.kind = cs_kind_t::gray;
        cs.ncomp = 1;
        bpc = 1;
    } else if (cso) {
        if (!resolve_cs(doc, *cso, resources, cs))
            return {};
    } else {
        // JPXDecode streams may omit /ColorSpace (ISO 32000-1 §7.4.9); use
        // /Decode length as a hint first, then refine from decoded byte count.
        cs.kind = cs_kind_t::rgb;
        cs.ncomp = 3;
        if (const ast::obj_t *do_ = lookup2(doc, dict, "/Decode", "/D")) {
            if (const auto *da = ast::get_if< ast::array_t >(*do_)) {
                if (da->size() == 2)      { cs.kind = cs_kind_t::gray; cs.ncomp = 1; }
                else if (da->size() == 6) { cs.kind = cs_kind_t::rgb;  cs.ncomp = 3; }
                else if (da->size() == 8) { cs.kind = cs_kind_t::cmyk; cs.ncomp = 4; }
            }
        }
    }

    const std::string data = decode_bytes(doc, dict, raw);
    if (data.empty())
        return {};

    // Infer omitted /BitsPerComponent and/or /ColorSpace (common on JPXDecode)
    // from the exact decoded buffer geometry.
    auto matches_size = [&](int nc, int bits) {
        const size_t rb = (size_t(w) * size_t(nc) * size_t(bits) + 7u) / 8u;
        return rb * size_t(h) == data.size();
    };

    if (!is_mask && (!bo || !cso)) {
        if (!matches_size(cs.ncomp, bpc)) {
            bool found = false;
            const int cand_bpc[] = { 8, 12, 16, 1, 2, 4 };
            const int cand_nc[]  = { cs.ncomp, 1, 3, 4 };
            for (int nc : cand_nc) {
                if (cso && nc != cs.ncomp)
                    continue;
                for (int bits : cand_bpc) {
                    if (bo && bits != bpc)
                        continue;
                    if (matches_size(nc, bits)) {
                        cs.ncomp = nc;
                        cs.kind = (nc == 1) ? cs_kind_t::gray
                                : (nc == 4) ? cs_kind_t::cmyk
                                            : cs_kind_t::rgb;
                        bpc = bits;
                        found = true;
                        break;
                    }
                }
                if (found)
                    break;
            }
        }
    }

    const size_t row_bytes = (size_t(w) * size_t(cs.ncomp) * size_t(bpc) + 7u) / 8u;
    if (data.size() < row_bytes * size_t(h))
        return {};

    // /Decode array (default [0 1] per component, [0 2^bpc-1] for Indexed,
    // or [0 100 amin amax bmin bmax] for CIE Lab).
    std::vector< double > dec_min(size_t(cs.ncomp), 0.0);
    std::vector< double > dec_max(size_t(cs.ncomp),
        cs.kind == cs_kind_t::indexed ? double((1u << bpc) - 1u) : 1.0);
    if (cs.kind == cs_kind_t::lab && cs.ncomp == 3) {
        dec_min = { 0.0, cs.lab_range[0], cs.lab_range[2] };
        dec_max = { 100.0, cs.lab_range[1], cs.lab_range[3] };
    }

    if (const ast::obj_t *do_ = lookup2(doc, dict, "/Decode", "/D")) {
        if (const auto *da = ast::get_if< ast::array_t >(*do_)) {
            if (da->size() >= size_t(cs.ncomp) * 2) {
                for (int c = 0; c < cs.ncomp; ++c) {
                    if (const ast::obj_t *mn = model::resolve(doc, (*da)[size_t(c) * 2]))
                        dec_min[size_t(c)] = as_num(*mn, dec_min[size_t(c)]);
                    if (const ast::obj_t *mx = model::resolve(doc, (*da)[size_t(c) * 2 + 1]))
                        dec_max[size_t(c)] = as_num(*mx, dec_max[size_t(c)]);
                }
            }
        }
    }

    const gray_mask_t smask = is_mask ? gray_mask_t{} : decode_smask(doc, dict);
    const bool have_smask = !smask.alpha.empty();

    surface_t out;
    out.width  = w;
    out.height = h;
    out.stride = w * 4;
    out.pixels.resize(size_t(w) * size_t(h));

    const double max_sample = double((1u << bpc) - 1u);
    const uint8_t mask_r = to_u8(fill_color.r);
    const uint8_t mask_g = to_u8(fill_color.g);
    const uint8_t mask_b = to_u8(fill_color.b);
    const uint8_t mask_a = to_u8(fill_color.a);

    double comp[4] = { 0, 0, 0, 0 };

    for (int y = 0; y < h; ++y) {
        const auto *row =
            reinterpret_cast< const uint8_t * >(data.data() + size_t(y) * row_bytes);

        for (int x = 0; x < w; ++x) {
            uint8_t r = 0, g = 0, b = 0, a = 255;

            if (is_mask) {
                const double t = double(read_sample(row, size_t(x), 1));
                const double v = dec_min[0] + t * (dec_max[0] - dec_min[0]);
                // PDF §8.9.6.2: decoded value 0 paints fill color; 1 is transparent.
                if (v < 0.5) {
                    r = mask_r; g = mask_g; b = mask_b; a = mask_a;
                } else {
                    a = 0;
                }
            } else if (cs.kind == cs_kind_t::indexed) {
                const double t = double(read_sample(row, size_t(x), bpc)) / max_sample;
                const int idx = std::clamp(
                    int(std::lround(dec_min[0] + t * (dec_max[0] - dec_min[0]))),
                    0, cs.hival);
                const size_t base_off = size_t(idx) * size_t(cs.base_ncomp);
                if (base_off + size_t(cs.base_ncomp) <= cs.palette.size()) {
                    for (int c = 0; c < cs.base_ncomp; ++c) {
                        const double u = double(static_cast< unsigned char >(
                                             cs.palette[base_off + size_t(c)])) / 255.0;
                        if (cs.base_kind == cs_kind_t::lab && cs.base_ncomp == 3) {
                            comp[c] = (c == 0) ? (u * 100.0)
                                    : (c == 1) ? (cs.lab_range[0] + u * (cs.lab_range[1] - cs.lab_range[0]))
                                               : (cs.lab_range[2] + u * (cs.lab_range[3] - cs.lab_range[2]));
                        } else {
                            comp[c] = u;
                        }
                    }
                    components_to_rgb(cs.base_kind, cs, comp, r, g, b);
                }
            } else {
                for (int c = 0; c < cs.ncomp; ++c) {
                    const uint32_t s = read_sample(row, size_t(x) * size_t(cs.ncomp) + size_t(c), bpc);
                    const double t = double(s) / max_sample;
                    comp[c] = dec_min[size_t(c)] + t * (dec_max[size_t(c)] - dec_min[size_t(c)]);
                }
                components_to_rgb(cs.kind, cs, comp, r, g, b);
            }

            if (have_smask) {
                const int sx = (x * smask.width) / w;
                const int sy = (y * smask.height) / h;
                a = smask.alpha[size_t(sy) * size_t(smask.width) + size_t(sx)];
            }

            out.pixels[size_t(y) * size_t(w) + size_t(x)] = pack_argb32(r, g, b, a);
        }
    }

    return out;
}

} // namespace ypdf::render
