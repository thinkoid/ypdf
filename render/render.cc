// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include "render.hh"
#include "func.hh"
#include "image.hh"

#include <ypdf/content/parse.hh>
#include <ypdf/parser/ast/string.hh>
#include <ypdf/stream/decode.hh>

#include <cairo/cairo.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ypdf::render {

namespace ast     = ypdf::parser::ast;
namespace content = ypdf::content;
namespace model   = ypdf::model;

namespace {

struct mat_t
{
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};

constexpr mat_t kIdentity{};

mat_t
mul(const mat_t &m1, const mat_t &m2)
{
    return {
        m1.a * m2.a + m1.b * m2.c,
        m1.a * m2.b + m1.b * m2.d,
        m1.c * m2.a + m1.d * m2.c,
        m1.c * m2.b + m1.d * m2.d,
        m1.e * m2.a + m1.f * m2.c + m2.e,
        m1.e * m2.b + m1.f * m2.d + m2.f
    };
}

mat_t
translate(double tx, double ty)
{
    return { 1, 0, 0, 1, tx, ty };
}

cairo_matrix_t
to_cairo(const mat_t &m)
{
    return { m.a, m.b, m.c, m.d, m.e, m.f };
}

model::rect_t
transform_rect(const mat_t &m, double x0, double y0, double x1, double y1)
{
    auto tx = [&](double x, double y) { return m.a * x + m.c * y + m.e; };
    auto ty = [&](double x, double y) { return m.b * x + m.d * y + m.f; };

    const double xs[4] = { tx(x0, y0), tx(x1, y0), tx(x0, y1), tx(x1, y1) };
    const double ys[4] = { ty(x0, y0), ty(x1, y0), ty(x0, y1), ty(x1, y1) };

    return {
        *std::min_element(xs, xs + 4),
        *std::min_element(ys, ys + 4),
        *std::max_element(xs, xs + 4),
        *std::max_element(ys, ys + 4)
    };
}

struct rgba_t
{
    double r = 0, g = 0, b = 0, a = 1;
};

struct cs_state_t
{
    enum class kind_t { gray, rgb, cmyk, lab, indexed, separation, devicen, pattern };

    kind_t kind    = kind_t::gray;
    int    ncomp   = 1;
    bool   is_none = false; // /Separation /None -> invisible
    bool   is_all  = false; // /Separation /All  -> black ink (1 - t)
    double lab_wp[3]    = { 0.9642, 1.0, 0.8249 };
    double lab_range[4] = { -100.0, 100.0, -100.0, 100.0 };
    const ast::obj_t *tint_fn = nullptr;
    std::shared_ptr< cs_state_t > alt;
    int         hival = 0;
    std::string lut;
};

using cairo_pat_ptr  = std::shared_ptr< cairo_pattern_t >;
using cairo_surf_ptr = std::shared_ptr< cairo_surface_t >;

struct pattern_src_t
{
    cairo_pat_ptr  pat;
    cairo_matrix_t dev_to_pat{ 1, 0, 0, 1, 0, 0 };
    bool           use_dev_matrix = false;
};

cairo_pat_ptr
make_pat_ptr(cairo_pattern_t *p)
{
    return cairo_pat_ptr(p, [](cairo_pattern_t *x) {
        if (x) cairo_pattern_destroy(x);
    });
}

cairo_surf_ptr
make_surf_ptr(cairo_surface_t *s)
{
    return cairo_surf_ptr(s, [](cairo_surface_t *x) {
        if (x) cairo_surface_destroy(x);
    });
}

struct gstate_t
{
    mat_t          ctm = kIdentity;
    rgba_t         fill{ 0, 0, 0, 1 };
    rgba_t         stroke{ 0, 0, 0, 1 };
    cs_state_t     fill_cs;
    cs_state_t     stroke_cs;
    pattern_src_t  fill_pat;
    pattern_src_t  stroke_pat;
    cairo_surf_ptr smask;

    // Text state (preserved across q/Q per ISO 32000-1 §9.3.1).
    const font_t *font        = nullptr;
    double        font_size   = 0.0;
    double        char_space  = 0.0;
    double        word_space  = 0.0;
    double        h_scale     = 1.0;
    double        leading     = 0.0;
    double        rise        = 0.0;
    int           render_mode = 0;
};

enum class clip_mode_t { none, nonzero, evenodd };

double
num(const ast::obj_t &o, double def = 0.0)
{
    if (const int *i = ast::get_if< int >(o))
        return double(*i);
    if (const double *d = ast::get_if< double >(o))
        return *d;
    return def;
}

rgba_t
cmyk_to_rgb(double c, double m, double y, double k, double a)
{
    const double r = (1.0 - std::clamp(c, 0.0, 1.0)) * (1.0 - std::clamp(k, 0.0, 1.0));
    const double g = (1.0 - std::clamp(m, 0.0, 1.0)) * (1.0 - std::clamp(k, 0.0, 1.0));
    const double b = (1.0 - std::clamp(y, 0.0, 1.0)) * (1.0 - std::clamp(k, 0.0, 1.0));
    return { r, g, b, a };
}

cs_state_t
make_device_cs(cs_state_t::kind_t k)
{
    cs_state_t cs;
    cs.kind = k;
    cs.ncomp = (k == cs_state_t::kind_t::cmyk) ? 4
             : (k == cs_state_t::kind_t::rgb)  ? 3
             : (k == cs_state_t::kind_t::pattern) ? 0
                                                  : 1;
    return cs;
}

cs_state_t
resolve_cs_state(model::doc_t &doc, const ast::obj_t &obj,
                 const ast::dict_t *resources, int depth = 0)
{
    if (depth > 8)
        return make_device_cs(cs_state_t::kind_t::gray);

    const ast::obj_t *r = model::resolve(doc, obj);
    if (!r)
        return make_device_cs(cs_state_t::kind_t::gray);

    if (const auto *n = ast::get_if< ast::name_t >(*r)) {
        if (*n == "/DeviceGray" || *n == "/G")
            return make_device_cs(cs_state_t::kind_t::gray);
        if (*n == "/DeviceRGB" || *n == "/RGB")
            return make_device_cs(cs_state_t::kind_t::rgb);
        if (*n == "/DeviceCMYK" || *n == "/CMYK")
            return make_device_cs(cs_state_t::kind_t::cmyk);
        if (*n == "/Pattern")
            return make_device_cs(cs_state_t::kind_t::pattern);
        if (resources) {
            if (const auto *csd = model::resolve_if< ast::dict_t >(
                    doc, *resources, "/ColorSpace")) {
                if (const ast::obj_t *sub = ast::lookup(*csd, *n))
                    return resolve_cs_state(doc, *sub, resources, depth + 1);
            }
        }
        return make_device_cs(cs_state_t::kind_t::gray);
    }

    const auto *arr = ast::get_if< ast::array_t >(*r);
    if (!arr || arr->empty())
        return make_device_cs(cs_state_t::kind_t::gray);

    const auto *fam = model::resolve_if< ast::name_t >(doc, (*arr)[0]);
    if (!fam)
        return make_device_cs(cs_state_t::kind_t::gray);

    if (*fam == "/DeviceGray" || *fam == "/CalGray")
        return make_device_cs(cs_state_t::kind_t::gray);
    if (*fam == "/DeviceRGB" || *fam == "/CalRGB")
        return make_device_cs(cs_state_t::kind_t::rgb);
    if (*fam == "/DeviceCMYK")
        return make_device_cs(cs_state_t::kind_t::cmyk);
    if (*fam == "/Lab" && arr->size() >= 2) {
        cs_state_t cs;
        cs.kind  = cs_state_t::kind_t::lab;
        cs.ncomp = 3;
        if (const auto *ld = model::resolve_if< ast::dict_t >(doc, (*arr)[1])) {
            if (const auto *wp = model::resolve_if< ast::array_t >(doc, *ld, "/WhitePoint");
                wp && wp->size() >= 3) {
                for (int i = 0; i < 3; ++i)
                    if (const ast::obj_t *v = model::resolve(doc, (*wp)[size_t(i)]))
                        cs.lab_wp[i] = num(*v, cs.lab_wp[i]);
            }
            if (const auto *rg = model::resolve_if< ast::array_t >(doc, *ld, "/Range");
                rg && rg->size() >= 4) {
                for (int i = 0; i < 4; ++i)
                    if (const ast::obj_t *v = model::resolve(doc, (*rg)[size_t(i)]))
                        cs.lab_range[i] = num(*v, cs.lab_range[i]);
            }
        }
        return cs;
    }
    if (*fam == "/Pattern") {
        cs_state_t cs = make_device_cs(cs_state_t::kind_t::pattern);
        if (arr->size() >= 2)
            cs.alt = std::make_shared< cs_state_t >(
                resolve_cs_state(doc, (*arr)[1], resources, depth + 1));
        return cs;
    }
    if (*fam == "/ICCBased" && arr->size() >= 2) {
        if (const auto sv = model::resolve_stream(doc, (*arr)[1])) {
            const ast::obj_t *n_obj = model::resolve(doc, *sv->dict, "/N");
            const int nc = n_obj ? int(num(*n_obj, 3.0)) : 3;
            if (nc == 1) return make_device_cs(cs_state_t::kind_t::gray);
            if (nc == 4) return make_device_cs(cs_state_t::kind_t::cmyk);
            return make_device_cs(cs_state_t::kind_t::rgb);
        }
        return make_device_cs(cs_state_t::kind_t::rgb);
    }
    if (*fam == "/Indexed" && arr->size() >= 4) {
        cs_state_t cs;
        cs.kind  = cs_state_t::kind_t::indexed;
        cs.ncomp = 1;
        cs.alt   = std::make_shared< cs_state_t >(
            resolve_cs_state(doc, (*arr)[1], resources, depth + 1));
        if (const ast::obj_t *hv = model::resolve(doc, (*arr)[2]))
            cs.hival = std::clamp(int(num(*hv, 0.0)), 0, 255);
        if (const auto sv = model::resolve_stream(doc, (*arr)[3])) {
            const auto resolver = [&](const ast::ref_t &rf) { return &model::fetch(doc, rf); };
            std::string raw(sv->data->begin(), sv->data->end());
            if (const auto dec = ypdf::stream::decode(*sv->dict, raw, resolver))
                cs.lut = *dec;
        } else if (const auto *s = model::resolve_if< ast::string_t >(doc, (*arr)[3])) {
            cs.lut = ast::decode_string(*s);
        }
        return cs;
    }
    if (*fam == "/Separation" && arr->size() >= 4) {
        cs_state_t cs;
        cs.kind  = cs_state_t::kind_t::separation;
        cs.ncomp = 1;
        if (const auto *cname = model::resolve_if< ast::name_t >(doc, (*arr)[1])) {
            cs.is_none = (*cname == "/None");
            cs.is_all  = (*cname == "/All");
        }
        cs.alt     = std::make_shared< cs_state_t >(
            resolve_cs_state(doc, (*arr)[2], resources, depth + 1));
        cs.tint_fn = &(*arr)[3];
        return cs;
    }
    if (*fam == "/DeviceN" && arr->size() >= 4) {
        cs_state_t cs;
        cs.kind = cs_state_t::kind_t::devicen;
        if (const auto *names = model::resolve_if< ast::array_t >(doc, (*arr)[1]))
            cs.ncomp = std::max(1, int(names->size()));
        cs.alt     = std::make_shared< cs_state_t >(
            resolve_cs_state(doc, (*arr)[2], resources, depth + 1));
        cs.tint_fn = &(*arr)[3];
        return cs;
    }

    return make_device_cs(cs_state_t::kind_t::gray);
}

rgba_t
eval_cs_color(model::doc_t &doc, const cs_state_t &cs,
              const std::vector< double > &vals, double alpha, int depth = 0)
{
    if (depth > 8 || vals.empty())
        return { 0, 0, 0, alpha };

    switch (cs.kind) {
    case cs_state_t::kind_t::gray: {
        const double v = std::clamp(vals[0], 0.0, 1.0);
        return { v, v, v, alpha };
    }
    case cs_state_t::kind_t::rgb: {
        if (vals.size() < 3) return { 0, 0, 0, alpha };
        return { std::clamp(vals[0], 0.0, 1.0),
                 std::clamp(vals[1], 0.0, 1.0),
                 std::clamp(vals[2], 0.0, 1.0), alpha };
    }
    case cs_state_t::kind_t::cmyk: {
        if (vals.size() < 4) return { 0, 0, 0, alpha };
        return cmyk_to_rgb(vals[0], vals[1], vals[2], vals[3], alpha);
    }
    case cs_state_t::kind_t::lab: {
        if (vals.size() < 3) return { 0, 0, 0, alpha };
        auto g = [](double x) {
            return (x >= 6.0 / 29.0) ? (x * x * x)
                                     : (108.0 / 841.0) * (x - 4.0 / 29.0);
        };
        const double L = std::clamp(vals[0], 0.0, 100.0);
        const double a = std::clamp(vals[1], cs.lab_range[0], cs.lab_range[1]);
        const double b = std::clamp(vals[2], cs.lab_range[2], cs.lab_range[3]);
        const double M = (L + 16.0) / 116.0;
        double X = cs.lab_wp[0] * g(M + a / 500.0);
        double Y = cs.lab_wp[1] * g(M);
        double Z = cs.lab_wp[2] * g(M - b / 200.0);
        if (cs.lab_wp[2] < 0.95) {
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
        return { gamma( 3.2406 * X - 1.5372 * Y - 0.4986 * Z),
                 gamma(-0.9689 * X + 1.8758 * Y + 0.0415 * Z),
                 gamma( 0.0557 * X - 0.2040 * Y + 1.0570 * Z), alpha };
    }
    case cs_state_t::kind_t::indexed: {
        if (!cs.alt) return { 0, 0, 0, alpha };
        const int idx = std::clamp(int(std::lround(vals[0])), 0, cs.hival);
        const int nc = std::max(1, cs.alt->ncomp);
        const size_t off = size_t(idx) * size_t(nc);
        if (off + size_t(nc) > cs.lut.size())
            return { 0, 0, 0, alpha };
        std::vector< double > av(static_cast< size_t >(nc));
        for (int i = 0; i < nc; ++i)
            av[size_t(i)] = double(static_cast< unsigned char >(cs.lut[off + size_t(i)])) / 255.0;
        return eval_cs_color(doc, *cs.alt, av, alpha, depth + 1);
    }
    case cs_state_t::kind_t::separation: {
        const double t = std::clamp(vals[0], 0.0, 1.0);
        if (cs.is_none)
            return { 0, 0, 0, 0 };
        if (cs.is_all)
            return { 1.0 - t, 1.0 - t, 1.0 - t, alpha };
        if (cs.tint_fn && cs.alt) {
            std::vector< double > av;
            if (eval_function(doc, *cs.tint_fn, { t }, av))
                return eval_cs_color(doc, *cs.alt, av, alpha, depth + 1);
        }
        return { 1.0 - t, 1.0 - t, 1.0 - t, alpha };
    }
    case cs_state_t::kind_t::devicen: {
        if (cs.tint_fn && cs.alt) {
            std::vector< double > av;
            if (eval_function(doc, *cs.tint_fn, vals, av))
                return eval_cs_color(doc, *cs.alt, av, alpha, depth + 1);
        }
        return { 0, 0, 0, alpha };
    }
    case cs_state_t::kind_t::pattern:
        return { 0, 0, 0, alpha };
    }
    return { 0, 0, 0, alpha };
}

std::optional< cairo_operator_t >
parse_blend_mode(const ast::name_t &n)
{
    if (n == "/Normal" || n == "/Compatible") return CAIRO_OPERATOR_OVER;
    if (n == "/Multiply")   return CAIRO_OPERATOR_MULTIPLY;
    if (n == "/Screen")     return CAIRO_OPERATOR_SCREEN;
    if (n == "/Overlay")    return CAIRO_OPERATOR_OVERLAY;
    if (n == "/Darken")     return CAIRO_OPERATOR_DARKEN;
    if (n == "/Lighten")    return CAIRO_OPERATOR_LIGHTEN;
    if (n == "/ColorDodge") return CAIRO_OPERATOR_COLOR_DODGE;
    if (n == "/ColorBurn")  return CAIRO_OPERATOR_COLOR_BURN;
    if (n == "/HardLight")  return CAIRO_OPERATOR_HARD_LIGHT;
    if (n == "/SoftLight")  return CAIRO_OPERATOR_SOFT_LIGHT;
    if (n == "/Difference") return CAIRO_OPERATOR_DIFFERENCE;
    if (n == "/Exclusion")  return CAIRO_OPERATOR_EXCLUSION;
    if (n == "/Hue")        return CAIRO_OPERATOR_HSL_HUE;
    if (n == "/Saturation") return CAIRO_OPERATOR_HSL_SATURATION;
    if (n == "/Color")      return CAIRO_OPERATOR_HSL_COLOR;
    if (n == "/Luminosity") return CAIRO_OPERATOR_HSL_LUMINOSITY;
    return {};
}

// Build a Cairo linear (Type 2) or radial (Type 3) gradient pattern for a PDF
// shading dictionary (ISO 32000-1 §8.7.4.5).
cairo_pat_ptr
build_shading_pattern(model::doc_t &doc, const ast::dict_t &sh_dict,
                      const ast::dict_t *resources)
{
    const ast::obj_t *st_obj = model::resolve(doc, sh_dict, "/ShadingType");
    if (!st_obj)
        return nullptr;
    const int stype = int(num(*st_obj, 0.0));
    if (stype != 2 && stype != 3)
        return nullptr;

    const auto *coords = model::resolve_if< ast::array_t >(doc, sh_dict, "/Coords");
    if (!coords)
        return nullptr;
    if ((stype == 2 && coords->size() < 4) || (stype == 3 && coords->size() < 6))
        return nullptr;

    const ast::obj_t *fn_obj = ast::lookup(sh_dict, "/Function");
    if (!fn_obj)
        return nullptr;

    cs_state_t cs = make_device_cs(cs_state_t::kind_t::rgb);
    if (const ast::obj_t *cso = ast::lookup(sh_dict, "/ColorSpace"))
        cs = resolve_cs_state(doc, *cso, resources);

    double t0 = 0.0, t1 = 1.0;
    if (const auto *dom = model::resolve_if< ast::array_t >(doc, sh_dict, "/Domain");
        dom && dom->size() >= 2) {
        t0 = num((*dom)[0], 0.0);
        t1 = num((*dom)[1], 1.0);
    }

    bool ext0 = false, ext1 = false;
    if (const auto *ext = model::resolve_if< ast::array_t >(doc, sh_dict, "/Extend");
        ext && ext->size() >= 2) {
        if (const bool *b = model::resolve_if< bool >(doc, (*ext)[0])) ext0 = *b;
        if (const bool *b = model::resolve_if< bool >(doc, (*ext)[1])) ext1 = *b;
    }

    auto cnum = [&](size_t i) -> double {
        const ast::obj_t *r = model::resolve(doc, (*coords)[i]);
        return r ? num(*r) : 0.0;
    };

    cairo_pattern_t *raw_pat =
        (stype == 2)
            ? cairo_pattern_create_linear(cnum(0), cnum(1), cnum(2), cnum(3))
            : cairo_pattern_create_radial(cnum(0), cnum(1), std::max(0.0, cnum(2)),
                                          cnum(3), cnum(4), std::max(0.0, cnum(5)));
    if (!raw_pat)
        return nullptr;
    cairo_pat_ptr pat = make_pat_ptr(raw_pat);

    constexpr int kStops = 64;
    if (!ext0 && ext1)
        cairo_pattern_add_color_stop_rgba(raw_pat, 0.0, 0, 0, 0, 0);

    for (int i = 0; i <= kStops; ++i) {
        const double u = double(i) / double(kStops);
        const double t = t0 + u * (t1 - t0);
        std::vector< double > out;
        if (!eval_function(doc, *fn_obj, { t }, out))
            return nullptr;
        const rgba_t c = eval_cs_color(doc, cs, out, 1.0);
        double stop_u = u;
        if (!ext0 && ext1 && i == 0)
            stop_u = 1e-5;
        else if (ext0 && !ext1 && i == kStops)
            stop_u = 1.0 - 1e-5;
        cairo_pattern_add_color_stop_rgba(raw_pat, stop_u, c.r, c.g, c.b, c.a);
    }

    if (ext0 && !ext1)
        cairo_pattern_add_color_stop_rgba(raw_pat, 1.0, 0, 0, 0, 0);

    cairo_pattern_set_extend(
        raw_pat, (ext0 || ext1) ? CAIRO_EXTEND_PAD : CAIRO_EXTEND_NONE);
    return pat;
}

// Collect object numbers of Optional Content Groups turned OFF by default in
// /Root -> /OCProperties -> /D -> /OFF (ISO 32000-1 §8.11.2.2).
std::unordered_set< int >
collect_off_ocgs(model::doc_t &doc)
{
    std::unordered_set< int > off;
    const auto *catalog = model::resolve_if< ast::dict_t >(doc, doc.trailer, "/Root");
    if (!catalog)
        return off;
    const auto *ocp = model::resolve_if< ast::dict_t >(doc, *catalog, "/OCProperties");
    if (!ocp)
        return off;
    const auto *def = model::resolve_if< ast::dict_t >(doc, *ocp, "/D");
    if (!def)
        return off;
    const auto *arr = model::resolve_if< ast::array_t >(doc, *def, "/OFF");
    if (!arr)
        return off;

    for (const auto &elem : *arr)
        if (const auto *r = ast::get_if< ast::ref_t >(elem))
            off.insert(r->num);

    return off;
}

bool
is_oc_hidden(model::doc_t &doc, const ast::obj_t &oc_obj,
             const std::unordered_set< int > &off_ocgs)
{
    if (off_ocgs.empty())
        return false;

    if (const auto *r = ast::get_if< ast::ref_t >(oc_obj))
        if (off_ocgs.count(r->num))
            return true;

    const auto *d = model::resolve_if< ast::dict_t >(doc, oc_obj);
    if (!d)
        return false;

    const auto *type = model::resolve_if< ast::name_t >(doc, *d, "/Type");
    if (!type || *type != "/OCMD")
        return false;

    const ast::obj_t *ocgs = ast::lookup(*d, "/OCGs");
    if (!ocgs)
        return false;

    const auto *pol = model::resolve_if< ast::name_t >(doc, *d, "/P");
    const std::string policy = pol ? *pol : "/AnyOn";

    std::vector< int > refs;
    if (const auto *r = ast::get_if< ast::ref_t >(*ocgs)) {
        if (const auto *arr = model::resolve_if< ast::array_t >(doc, *ocgs)) {
            for (const auto &e : *arr)
                if (const auto *er = ast::get_if< ast::ref_t >(e))
                    refs.push_back(er->num);
        } else {
            refs.push_back(r->num);
        }
    } else if (const auto *arr = ast::get_if< ast::array_t >(*ocgs)) {
        for (const auto &e : *arr)
            if (const auto *er = ast::get_if< ast::ref_t >(e))
                refs.push_back(er->num);
    }

    if (refs.empty())
        return false;

    size_t on_count = 0;
    for (int num : refs)
        if (!off_ocgs.count(num))
            ++on_count;

    if (policy == "/AllOn")  return on_count != refs.size();
    if (policy == "/AnyOff") return on_count == refs.size();
    if (policy == "/AllOff") return on_count > 0;
    return on_count == 0; // /AnyOn (default)
}

struct gfx_t
{
    model::doc_t                   &doc;
    font_cache_t                   &fonts;
    cairo_t                        *cr;       // null when extracting text only
    page_text_t                    *text_out; // non-null when extracting text
    const options_t                &opts;
    const std::unordered_set< int > &off_ocgs;
    int                             target_w = 0;
    int                             target_h = 0;
    cairo_matrix_t                  page_ctm{ 1, 0, 0, 1, 0, 0 };
    std::vector< gstate_t >         stack;
    std::vector< bool >             oc_stack; // true when BDC entered a hidden OC layer
    int                             oc_hidden_depth = 0;
    clip_mode_t                     pending_clip = clip_mode_t::none;
    int                             form_depth   = 0;
    bool                            uncolored_context = false;
    std::vector< cairo_path_t * >   text_clip_paths;

    // Text object matrices (reset by BT).
    mat_t tm  = kIdentity;
    mat_t tlm = kIdentity;

    // Previous glyph position in user space for word/line break detection.
    bool   have_prev_glyph = false;
    double prev_x2 = 0.0, prev_y = 0.0, prev_em = 0.0;

    gfx_t(model::doc_t &d, font_cache_t &fc, cairo_t *c, page_text_t *to,
          const options_t &o, const std::unordered_set< int > &off,
          int tw = 0, int th = 0, int fdepth = 0)
        : doc(d), fonts(fc), cr(c), text_out(to), opts(o), off_ocgs(off),
          target_w(tw), target_h(th), form_depth(fdepth)
    {
        if (cr)
            cairo_get_matrix(cr, &page_ctm);
        stack.push_back(gstate_t{});
    }

    ~gfx_t()
    {
        clear_text_clip();
    }

    void clear_text_clip()
    {
        for (cairo_path_t *p : text_clip_paths)
            if (p) cairo_path_destroy(p);
        text_clip_paths.clear();
    }

    void apply_text_clip()
    {
        if (!cr || text_clip_paths.empty()) {
            clear_text_clip();
            return;
        }
        cairo_matrix_t saved;
        cairo_get_matrix(cr, &saved);
        cairo_identity_matrix(cr);
        cairo_new_path(cr);
        for (cairo_path_t *p : text_clip_paths) {
            if (p) {
                cairo_append_path(cr, p);
                cairo_path_destroy(p);
            }
        }
        text_clip_paths.clear();
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
        cairo_clip(cr);
        cairo_set_matrix(cr, &saved);
    }

    gstate_t &gs() { return stack.back(); }

    // RAII helper: when an ExtGState /SMask is active, redirect painting to a
    // Cairo group and composite it back through the device-space A8 mask.
    struct smask_scope_t
    {
        cairo_t         *cr;
        cairo_surface_t *mask;

        smask_scope_t(cairo_t *c, cairo_surface_t *m)
            : cr(c), mask(m)
        {
            if (cr && mask)
                cairo_push_group(cr);
        }

        ~smask_scope_t()
        {
            if (cr && mask) {
                cairo_pattern_t *grp = cairo_pop_group(cr);
                cairo_save(cr);
                cairo_set_source(cr, grp);
                cairo_identity_matrix(cr);
                cairo_mask_surface(cr, mask, 0.0, 0.0);
                cairo_restore(cr);
                cairo_pattern_destroy(grp);
            }
        }
    };

    void apply_pattern_source(const pattern_src_t &ps)
    {
        if (ps.use_dev_matrix) {
            cairo_matrix_t cur, m;
            cairo_get_matrix(cr, &cur);
            cairo_matrix_multiply(&m, &cur, &ps.dev_to_pat);
            cairo_pattern_set_matrix(ps.pat.get(), &m);
        }
        cairo_set_source(cr, ps.pat.get());
    }

    void set_fill()
    {
        if (gs().fill_pat.pat) {
            apply_pattern_source(gs().fill_pat);
        } else {
            const auto &c = gs().fill;
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
        }
    }

    void set_stroke()
    {
        if (gs().stroke_pat.pat) {
            apply_pattern_source(gs().stroke_pat);
        } else {
            const auto &c = gs().stroke;
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
        }
    }

    void finish_path()
    {
        if (!cr) {
            pending_clip = clip_mode_t::none;
            return;
        }

        if (pending_clip == clip_mode_t::nonzero) {
            cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
            cairo_clip(cr);
        } else if (pending_clip == clip_mode_t::evenodd) {
            cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
            cairo_clip(cr);
        } else {
            cairo_new_path(cr);
        }
        pending_clip = clip_mode_t::none;
    }

    void set_line_cap(int cap)
    {
        if (!cr) return;
        switch (cap) {
        case 1:  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); break;
        case 2:  cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE); break;
        default: cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT); break;
        }
    }

    void set_line_join(int join)
    {
        if (!cr) return;
        switch (join) {
        case 1:  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND); break;
        case 2:  cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL); break;
        default: cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER); break;
        }
    }

    cairo_surf_ptr build_smask(const ast::dict_t &sm_dict,
                               const ast::dict_t *resources)
    {
        if (!cr || target_w <= 0 || target_h <= 0 || form_depth >= 12)
            return nullptr;

        const auto *subtype = model::resolve_if< ast::name_t >(doc, sm_dict, "/S");
        if (!subtype || (*subtype != "/Alpha" && *subtype != "/Luminosity"))
            return nullptr;
        const bool is_lum = (*subtype == "/Luminosity");

        const ast::obj_t *g_obj = ast::lookup(sm_dict, "/G");
        if (!g_obj)
            return nullptr;
        const auto sv = model::resolve_stream(doc, *g_obj);
        if (!sv)
            return nullptr;

        cairo_surface_t *tmp = cairo_image_surface_create(
            CAIRO_FORMAT_ARGB32, target_w, target_h);
        if (!tmp || cairo_surface_status(tmp) != CAIRO_STATUS_SUCCESS) {
            if (tmp) cairo_surface_destroy(tmp);
            return nullptr;
        }
        cairo_t *mcr = cairo_create(tmp);

        // Luminosity masks start with backdrop /BC (default opaque black);
        // Alpha masks start fully transparent.
        if (is_lum) {
            double br = 0.0, bg = 0.0, bb = 0.0;
            if (const auto *bc = model::resolve_if< ast::array_t >(doc, sm_dict, "/BC")) {
                if (bc->size() == 1) {
                    br = bg = bb = std::clamp(num((*bc)[0]), 0.0, 1.0);
                } else if (bc->size() == 3) {
                    br = std::clamp(num((*bc)[0]), 0.0, 1.0);
                    bg = std::clamp(num((*bc)[1]), 0.0, 1.0);
                    bb = std::clamp(num((*bc)[2]), 0.0, 1.0);
                } else if (bc->size() >= 4) {
                    const rgba_t c = cmyk_to_rgb(num((*bc)[0]), num((*bc)[1]),
                                                 num((*bc)[2]), num((*bc)[3]), 1.0);
                    br = c.r; bg = c.g; bb = c.b;
                }
            }
            cairo_set_source_rgba(mcr, br, bg, bb, 1.0);
            cairo_paint(mcr);
        }

        // ISO 32000-1 §11.6.5.2: /G is evaluated in the CTM active at `gs`.
        cairo_matrix_t cur_mat;
        cairo_get_matrix(cr, &cur_mat);
        cairo_set_matrix(mcr, &cur_mat);

        gfx_t sub(doc, fonts, mcr, nullptr, opts, off_ocgs,
                  target_w, target_h, form_depth + 1);
        sub.exec_form_stream(*sv->dict, *sv->data, resources, nullptr, nullptr);

        cairo_destroy(mcr);
        cairo_surface_flush(tmp);

        cairo_surface_t *a8 = cairo_image_surface_create(
            CAIRO_FORMAT_A8, target_w, target_h);
        if (!a8 || cairo_surface_status(a8) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(tmp);
            if (a8) cairo_surface_destroy(a8);
            return nullptr;
        }

        const ast::obj_t *tr_obj = ast::lookup(sm_dict, "/TR");
        uint8_t tr_lut[256];
        bool use_tr = false;
        if (tr_obj) {
            const ast::obj_t *tr_res = model::resolve(doc, *tr_obj);
            const auto *tr_name = tr_res ? ast::get_if< ast::name_t >(*tr_res) : nullptr;
            if (!tr_name || *tr_name != "/Identity") {
                use_tr = true;
                for (int i = 0; i < 256; ++i) {
                    std::vector< double > out;
                    if (eval_function(doc, *tr_obj, { double(i) / 255.0 }, out) &&
                        !out.empty())
                        tr_lut[i] = uint8_t(std::clamp(
                            std::lround(out[0] * 255.0), 0l, 255l));
                    else
                        tr_lut[i] = uint8_t(i);
                }
            }
        }

        const unsigned char *src = cairo_image_surface_get_data(tmp);
        const int src_stride = cairo_image_surface_get_stride(tmp);
        unsigned char *dst = cairo_image_surface_get_data(a8);
        const int dst_stride = cairo_image_surface_get_stride(a8);

        for (int y = 0; y < target_h; ++y) {
            const auto *srow = reinterpret_cast< const uint32_t * >(
                src + size_t(y) * size_t(src_stride));
            unsigned char *drow = dst + size_t(y) * size_t(dst_stride);
            for (int x = 0; x < target_w; ++x) {
                const uint32_t px = srow[x];
                uint8_t m = 0;
                if (!is_lum) {
                    m = uint8_t((px >> 24) & 0xffu);
                } else {
                    const double r = double((px >> 16) & 0xffu);
                    const double g = double((px >> 8) & 0xffu);
                    const double b = double(px & 0xffu);
                    m = uint8_t(std::clamp(
                        std::lround(0.299 * r + 0.587 * g + 0.114 * b), 0l, 255l));
                }
                drow[x] = use_tr ? tr_lut[m] : m;
            }
        }

        cairo_surface_mark_dirty(a8);
        cairo_surface_destroy(tmp);
        return make_surf_ptr(a8);
    }

    void apply_extgstate(const ast::dict_t *resources, const ast::name_t &name)
    {
        if (!resources)
            return;
        const auto *gs_dict =
            model::resolve_if< ast::dict_t >(doc, *resources, "/ExtGState");
        if (!gs_dict)
            return;
        const auto *entry = model::resolve_if< ast::dict_t >(doc, *gs_dict, name);
        if (!entry)
            return;

        if (const ast::obj_t *v = model::resolve(doc, *entry, "/ca"))
            gs().fill.a = std::clamp(num(*v, 1.0), 0.0, 1.0);
        if (const ast::obj_t *v = model::resolve(doc, *entry, "/CA"))
            gs().stroke.a = std::clamp(num(*v, 1.0), 0.0, 1.0);
        if (cr) {
            if (const ast::obj_t *v = model::resolve(doc, *entry, "/LW"))
                cairo_set_line_width(cr, num(*v, 1.0));
            if (const int *v = model::resolve_if< int >(doc, *entry, "/LC"))
                set_line_cap(*v);
            if (const int *v = model::resolve_if< int >(doc, *entry, "/LJ"))
                set_line_join(*v);
            if (const ast::obj_t *v = model::resolve(doc, *entry, "/ML"))
                cairo_set_miter_limit(cr, num(*v, 10.0));

            // Blend mode (/BM): name or preference-ordered array of names.
            if (const ast::obj_t *bm = model::resolve(doc, *entry, "/BM")) {
                if (const auto *bn = ast::get_if< ast::name_t >(*bm)) {
                    if (const auto op = parse_blend_mode(*bn))
                        cairo_set_operator(cr, *op);
                } else if (const auto *ba = ast::get_if< ast::array_t >(*bm)) {
                    for (const auto &e : *ba) {
                        if (const auto *bn = model::resolve_if< ast::name_t >(doc, e)) {
                            if (const auto op = parse_blend_mode(*bn)) {
                                cairo_set_operator(cr, *op);
                                break;
                            }
                        }
                    }
                }
            }

            // Soft mask (/SMask): /None clears; dict builds A8 mask from /G.
            if (const ast::obj_t *sm = model::resolve(doc, *entry, "/SMask")) {
                if (const auto *sn = ast::get_if< ast::name_t >(*sm)) {
                    if (*sn == "/None")
                        gs().smask.reset();
                } else if (const auto *sd = ast::get_if< ast::dict_t >(*sm)) {
                    gs().smask = build_smask(*sd, resources);
                }
            }
        }
    }

    pattern_src_t build_tiling_pattern(const ast::dict_t &pdict,
                                       const ast::stream_t &pdata,
                                       const ast::dict_t *fallback_res,
                                       const rgba_t *tint_color)
    {
        pattern_src_t out;
        if (!cr || form_depth >= 12)
            return out;

        const ast::obj_t *pt_obj = model::resolve(doc, pdict, "/PaintType");
        const int paint_type = pt_obj ? int(num(*pt_obj, 1.0)) : 1;

        const ast::obj_t *xs_obj = model::resolve(doc, pdict, "/XStep");
        const ast::obj_t *ys_obj = model::resolve(doc, pdict, "/YStep");
        if (!xs_obj || !ys_obj)
            return out;
        const double xstep = std::abs(num(*xs_obj, 0.0));
        const double ystep = std::abs(num(*ys_obj, 0.0));
        if (xstep <= 1e-4 || ystep <= 1e-4)
            return out;

        double bx1 = 0, by1 = 0, bx2 = xstep, by2 = ystep;
        if (const auto *bbox = model::resolve_if< ast::array_t >(doc, pdict, "/BBox");
            bbox && bbox->size() == 4) {
            bx1 = std::min(num((*bbox)[0]), num((*bbox)[2]));
            by1 = std::min(num((*bbox)[1]), num((*bbox)[3]));
            bx2 = std::max(num((*bbox)[0]), num((*bbox)[2]));
            by2 = std::max(num((*bbox)[1]), num((*bbox)[3]));
        }

        cairo_matrix_t pmat{ 1, 0, 0, 1, 0, 0 };
        if (const auto *pm = model::resolve_if< ast::array_t >(doc, pdict, "/Matrix");
            pm && pm->size() == 6) {
            pmat = { num((*pm)[0]), num((*pm)[1]), num((*pm)[2]),
                     num((*pm)[3]), num((*pm)[4]), num((*pm)[5]) };
        }

        // Map pattern space -> device space = page_ctm(pmat(p)).
        cairo_matrix_t pat_to_dev;
        cairo_matrix_multiply(&pat_to_dev, &pmat, &page_ctm);
        cairo_matrix_t dev_to_pat = pat_to_dev;
        if (cairo_matrix_invert(&dev_to_pat) != CAIRO_STATUS_SUCCESS)
            return out;

        const double sx_dev = std::max(0.25, std::hypot(pat_to_dev.xx, pat_to_dev.yx));
        const double sy_dev = std::max(0.25, std::hypot(pat_to_dev.xy, pat_to_dev.yy));
        const int tw = std::clamp(int(std::lround(xstep * sx_dev)), 1, 2048);
        const int th = std::clamp(int(std::lround(ystep * sy_dev)), 1, 2048);

        const auto resolver = [this](const ast::ref_t &r) {
            return &model::fetch(doc, r);
        };
        std::string raw(pdata.begin(), pdata.end());
        const auto decoded = ypdf::stream::decode(pdict, raw, resolver);
        if (!decoded)
            return out;
        std::vector< content::op_t > ops;
        if (!content::parse(decoded->data(), decoded->data() + decoded->size(), ops))
            return out;

        cairo_surface_t *tile = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tw, th);
        if (!tile || cairo_surface_status(tile) != CAIRO_STATUS_SUCCESS) {
            if (tile) cairo_surface_destroy(tile);
            return out;
        }
        cairo_t *tcr = cairo_create(tile);

        const double scale_x = double(tw) / xstep;
        const double scale_y = double(th) / ystep;
        const auto *pres = model::resolve_if< ast::dict_t >(doc, pdict, "/Resources");

        // Render cell into [0..tw, 0..th], wrapping if /BBox crosses cell boundaries.
        const int kx0 = int(std::floor(bx1 / xstep));
        const int kx1 = int(std::ceil(bx2 / xstep)) - 1;
        const int ky0 = int(std::floor(by1 / ystep));
        const int ky1 = int(std::ceil(by2 / ystep)) - 1;
        const int span_x = std::min(kx1 - kx0, 2);
        const int span_y = std::min(ky1 - ky0, 2);

        for (int iy = 0; iy <= span_y; ++iy) {
            for (int ix = 0; ix <= span_x; ++ix) {
                const double ox = (kx0 + ix) * xstep;
                const double oy = (ky0 + iy) * ystep;
                cairo_save(tcr);
                cairo_scale(tcr, scale_x, scale_y);
                cairo_translate(tcr, -ox, -oy);
                cairo_rectangle(tcr, bx1, by1, bx2 - bx1, by2 - by1);
                cairo_clip(tcr);

                gfx_t sub(doc, fonts, tcr, nullptr, opts, off_ocgs,
                          tw, th, form_depth + 1);
                if (paint_type == 2 && tint_color) {
                    sub.uncolored_context = true;
                    sub.gs().fill   = *tint_color;
                    sub.gs().stroke = *tint_color;
                }
                sub.run(ops, pres ? pres : fallback_res);
                cairo_restore(tcr);
            }
        }

        cairo_destroy(tcr);
        cairo_surface_flush(tile);

        cairo_pattern_t *cpat = cairo_pattern_create_for_surface(tile);
        cairo_surface_destroy(tile);
        if (!cpat)
            return out;

        cairo_pattern_set_extend(cpat, CAIRO_EXTEND_REPEAT);
        cairo_pattern_set_filter(cpat, CAIRO_FILTER_GOOD);

        // Device -> pattern space -> tile pixel space.
        cairo_matrix_t pat_to_tile;
        cairo_matrix_init_scale(&pat_to_tile, scale_x, scale_y);
        cairo_matrix_multiply(&out.dev_to_pat, &dev_to_pat, &pat_to_tile);
        out.use_dev_matrix = true;
        out.pat = make_pat_ptr(cpat);
        return out;
    }

    void apply_scn(const std::vector< ast::obj_t > &args,
                   const cs_state_t &cs, rgba_t &dst, pattern_src_t &dst_pat,
                   const ast::dict_t *resources)
    {
        dst_pat = pattern_src_t{};

        if (!args.empty()) {
            if (const auto *pname = ast::get_if< ast::name_t >(args.back());
                pname && cs.kind == cs_state_t::kind_t::pattern) {
                if (!resources)
                    return;
                const auto *pats = model::resolve_if< ast::dict_t >(
                    doc, *resources, "/Pattern");
                if (!pats)
                    return;
                const ast::obj_t *pentry = ast::lookup(*pats, *pname);
                if (!pentry)
                    return;

                // Optional base-color operands for uncolored (/PaintType 2) tiling patterns.
                rgba_t tint{ dst.r, dst.g, dst.b, dst.a };
                bool have_tint = false;
                if (cs.alt && args.size() > 1) {
                    std::vector< double > tv;
                    for (size_t i = 0; i + 1 < args.size(); ++i)
                        if (ast::is< int >(args[i]) || ast::is< double >(args[i]))
                            tv.push_back(num(args[i]));
                    if (!tv.empty()) {
                        tint = eval_cs_color(doc, *cs.alt, tv, dst.a);
                        have_tint = true;
                    }
                }

                if (const auto sv = model::resolve_stream(doc, *pentry)) {
                    const ast::obj_t *pt = model::resolve(doc, *sv->dict, "/PatternType");
                    if (pt && int(num(*pt)) == 1) {
                        dst_pat = build_tiling_pattern(
                            *sv->dict, *sv->data, resources,
                            have_tint ? &tint : &dst);
                        return;
                    }
                }

                if (const auto *pdict = model::resolve_if< ast::dict_t >(doc, *pentry)) {
                    const ast::obj_t *pt = model::resolve(doc, *pdict, "/PatternType");
                    if (pt && int(num(*pt)) == 2) {
                        if (const auto *sh = model::resolve_if< ast::dict_t >(
                                doc, *pdict, "/Shading")) {
                            cairo_pat_ptr sp = build_shading_pattern(doc, *sh, resources);
                            if (sp) {
                                cairo_matrix_t pmat{ 1, 0, 0, 1, 0, 0 };
                                if (const auto *pm = model::resolve_if< ast::array_t >(
                                        doc, *pdict, "/Matrix");
                                    pm && pm->size() == 6) {
                                    pmat = { num((*pm)[0]), num((*pm)[1]), num((*pm)[2]),
                                             num((*pm)[3]), num((*pm)[4]), num((*pm)[5]) };
                                }
                                cairo_matrix_t pat_to_dev;
                                cairo_matrix_multiply(&pat_to_dev, &pmat, &page_ctm);
                                if (cairo_matrix_invert(&pat_to_dev) == CAIRO_STATUS_SUCCESS) {
                                    dst_pat.dev_to_pat = pat_to_dev;
                                    dst_pat.use_dev_matrix = true;
                                }
                                dst_pat.pat = std::move(sp);
                            }
                        }
                    }
                }
                return;
            }
        }

        std::vector< double > vals;
        for (const auto &a : args) {
            if (ast::is< int >(a) || ast::is< double >(a))
                vals.push_back(num(a));
        }
        if (vals.empty())
            return;

        dst = eval_cs_color(doc, cs, vals, dst.a);
    }

    void paint_shading(const ast::dict_t *resources, const ast::name_t &name)
    {
        if (!cr || !resources || oc_hidden_depth > 0)
            return;

        const auto *shs =
            model::resolve_if< ast::dict_t >(doc, *resources, "/Shading");
        if (!shs)
            return;
        const auto *sh_dict = model::resolve_if< ast::dict_t >(doc, *shs, name);
        if (!sh_dict)
            return;

        cairo_pat_ptr pat = build_shading_pattern(doc, *sh_dict, resources);
        if (!pat)
            return;

        smask_scope_t sm(cr, gs().smask.get());
        cairo_save(cr);

        if (const auto *bbox = model::resolve_if< ast::array_t >(doc, *sh_dict, "/BBox");
            bbox && bbox->size() == 4) {
            const double x1 = num((*bbox)[0]), y1 = num((*bbox)[1]);
            const double x2 = num((*bbox)[2]), y2 = num((*bbox)[3]);
            cairo_rectangle(cr, x1, y1, x2 - x1, y2 - y1);
            cairo_clip(cr);
        }

        if (const auto *bg = model::resolve_if< ast::array_t >(doc, *sh_dict, "/Background");
            bg && !bg->empty()) {
            cs_state_t cs = make_device_cs(cs_state_t::kind_t::rgb);
            if (const ast::obj_t *cso = ast::lookup(*sh_dict, "/ColorSpace"))
                cs = resolve_cs_state(doc, *cso, resources);
            std::vector< double > bv;
            bv.reserve(bg->size());
            for (const auto &e : *bg)
                if (const ast::obj_t *r = model::resolve(doc, e))
                    bv.push_back(num(*r));
            const rgba_t c = eval_cs_color(doc, cs, bv, gs().fill.a);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
            cairo_paint(cr);
        }

        cairo_set_source(cr, pat.get());
        if (gs().fill.a < 1.0)
            cairo_paint_with_alpha(cr, gs().fill.a);
        else
            cairo_paint(cr);

        cairo_restore(cr);
    }

    void select_font(const ast::dict_t *resources, const ast::name_t &name,
                     double size)
    {
        gs().font_size = size;
        gs().font = nullptr;
        if (!resources)
            return;
        const auto *font_dict =
            model::resolve_if< ast::dict_t >(doc, *resources, "/Font");
        if (!font_dict)
            return;
        if (const auto *fd = model::resolve_if< ast::dict_t >(doc, *font_dict, name))
            gs().font = fonts.get(doc, *fd);
    }

    void show_string(const ast::string_t &raw_lexeme, const ast::dict_t *resources)
    {
        const font_t *f = gs().font;
        if (!f || gs().font_size == 0.0)
            return;

        const std::string bytes = ast::decode_string(raw_lexeme);
        if (bytes.empty())
            return;

        const auto glyphs = f->decode(bytes);
        if (glyphs.empty())
            return;

        const double fs = gs().font_size;
        const double hs = gs().h_scale;
        const mat_t  t_glyph = mul(translate(0.0, gs().rise), tm);
        const mat_t  u_mat   = mul(t_glyph, gs().ctm);

        std::vector< cairo_glyph_t > batch;
        if (cr && f->cairo_face && gs().render_mode != 3)
            batch.reserve(glyphs.size());

        double local_x = 0.0;

        for (const auto &g : glyphs) {
            const double gw = (g.width / 1000.0) * fs * hs;
            const double extra_w = (!f->is_cid && g.code == 32u) ? gs().word_space : 0.0;
            const double adv = gw + (gs().char_space + extra_w) * hs;

            if (f->is_type3) {
                if (cr && oc_hidden_depth == 0 && gs().render_mode != 3 &&
                    f->char_procs && g.code < 256 && form_depth < 16) {
                    const std::string &gname = f->enc_names[g.code];
                    if (!gname.empty()) {
                        if (const ast::obj_t *cp = ast::lookup(*f->char_procs, "/" + gname)) {
                            if (const auto sv = model::resolve_stream(doc, *cp)) {
                                const auto resolver = [this](const ast::ref_t &r) {
                                    return &model::fetch(doc, r);
                                };
                                std::string raw(sv->data->begin(), sv->data->end());
                                if (const auto dec = ypdf::stream::decode(*sv->dict, raw, resolver)) {
                                    std::vector< content::op_t > cops;
                                    if (content::parse(dec->data(), dec->data() + dec->size(), cops)) {
                                        smask_scope_t sm(cr, gs().smask.get());
                                        cairo_save(cr);
                                        const mat_t gpos = mul(translate(local_x, 0.0), t_glyph);
                                        const cairo_matrix_t cm = to_cairo(gpos);
                                        cairo_transform(cr, &cm);
                                        cairo_scale(cr, fs * hs, fs);
                                        const cairo_matrix_t fm{
                                            f->font_matrix[0], f->font_matrix[1],
                                            f->font_matrix[2], f->font_matrix[3],
                                            f->font_matrix[4], f->font_matrix[5]
                                        };
                                        cairo_transform(cr, &fm);

                                        gfx_t sub(doc, fonts, cr, nullptr, opts, off_ocgs,
                                                  target_w, target_h, form_depth + 1);
                                        sub.gs().fill       = gs().fill;
                                        sub.gs().stroke     = gs().fill;
                                        sub.gs().fill_pat   = gs().fill_pat;
                                        sub.gs().stroke_pat = gs().fill_pat;
                                        sub.run(cops, f->type3_resources ? f->type3_resources : resources);
                                        cairo_restore(cr);
                                    }
                                }
                            }
                        }
                    }
                }
            } else if (cr && f->cairo_face && g.gid != 0 && gs().render_mode != 3) {
                batch.push_back(cairo_glyph_t{ g.gid, local_x, 0.0 });
            }

            if (text_out && oc_hidden_depth == 0 && !g.utf8.empty()) {
                const model::rect_t r = transform_rect(
                    u_mat, local_x, -0.2 * fs, local_x + std::max(gw, 0.1 * std::abs(fs)),
                    0.85 * fs);
                const double em = std::max(1.0, std::abs(fs) *
                    std::hypot(u_mat.a, u_mat.b));

                if (have_prev_glyph) {
                    const double dy = std::abs(r.y1 - prev_y);
                    const double dx = r.x1 - prev_x2;
                    if (dy > 0.5 * std::max(em, prev_em)) {
                        if (!text_out->text.empty() && text_out->text.back() != '\n')
                            text_out->text.push_back('\n');
                    } else if (dx > 0.22 * std::max(em, prev_em)) {
                        if (!text_out->text.empty() &&
                            text_out->text.back() != ' ' &&
                            text_out->text.back() != '\n' &&
                            g.utf8 != " ")
                            text_out->text.push_back(' ');
                    }
                }

                const size_t start = text_out->text.size();
                text_out->text += g.utf8;
                text_out->glyphs.push_back(text_glyph_t{ start, g.utf8.size(), r });

                have_prev_glyph = true;
                prev_x2 = r.x2;
                prev_y  = r.y1;
                prev_em = em;
            }

            local_x += adv;
        }

        if (cr && !batch.empty() && oc_hidden_depth == 0) {
            const int mode = gs().render_mode;
            const bool do_fill   = (mode == 0 || mode == 2 || mode == 4 || mode == 6);
            const bool do_stroke = (mode == 1 || mode == 2 || mode == 5 || mode == 6);
            const bool do_clip   = (mode >= 4 && mode <= 7);

            smask_scope_t sm(cr, gs().smask.get());
            cairo_save(cr);
            const cairo_matrix_t cm = to_cairo(t_glyph);
            cairo_transform(cr, &cm);
            cairo_set_font_face(cr, f->cairo_face);
            // Negative yy flips Cairo's Y-down glyph coords to match PDF Y-up.
            const cairo_matrix_t fm{ fs * hs, 0.0, 0.0, -fs, 0.0, 0.0 };
            cairo_set_font_matrix(cr, &fm);

            if (do_fill && !do_stroke && !do_clip) {
                set_fill();
                cairo_show_glyphs(cr, batch.data(), int(batch.size()));
            } else {
                cairo_glyph_path(cr, batch.data(), int(batch.size()));
                if (do_fill) {
                    set_fill();
                    cairo_fill_preserve(cr);
                }
                if (do_stroke) {
                    set_stroke();
                    cairo_stroke_preserve(cr);
                }
                if (do_clip) {
                    cairo_identity_matrix(cr);
                    text_clip_paths.push_back(cairo_copy_path(cr));
                }
                cairo_new_path(cr);
            }

            cairo_restore(cr);
        }

        tm = mul(translate(local_x, 0.0), tm);
    }

    void paint_image(const ast::dict_t &dict, const ast::stream_t &raw,
                     const ast::dict_t *resources)
    {
        if (!cr || oc_hidden_depth > 0)
            return;

        const rgba_color_t fill{ gs().fill.r, gs().fill.g, gs().fill.b, gs().fill.a };
        surface_t img = decode_image(doc, dict, raw, resources, fill);
        if (img.empty())
            return;

        cairo_surface_t *is = cairo_image_surface_create_for_data(
            reinterpret_cast< unsigned char * >(img.pixels.data()),
            CAIRO_FORMAT_ARGB32, img.width, img.height, img.stride);

        // Measure device-space footprint of the [0..1, 0..1] unit square so
        // downscaled images use a smoothing filter (avoiding moire on 1-bit
        // halftones/grids) while uninterpolated upscaling stays nearest.
        double ux = 1.0, uy = 0.0, vx = 0.0, vy = 1.0;
        cairo_user_to_device_distance(cr, &ux, &uy);
        cairo_user_to_device_distance(cr, &vx, &vy);
        const bool downscale =
            double(img.width) > std::hypot(ux, uy) * 1.05 ||
            double(img.height) > std::hypot(vx, vy) * 1.05;

        smask_scope_t sm(cr, gs().smask.get());
        cairo_save(cr);
        // Clip to the PDF image unit square [0..1, 0..1] so CAIRO_EXTEND_PAD
        // never smears border pixels outside the image bounds.
        cairo_rectangle(cr, 0.0, 0.0, 1.0, 1.0);
        cairo_clip(cr);
        // Map Cairo image [0..W, 0..H] onto the PDF unit square [0..1, 1..0].
        cairo_translate(cr, 0.0, 1.0);
        cairo_scale(cr, 1.0 / double(img.width), -1.0 / double(img.height));
        cairo_set_source_surface(cr, is, 0.0, 0.0);
        cairo_pattern_t *pat = cairo_get_source(cr);
        cairo_pattern_set_extend(pat, CAIRO_EXTEND_PAD);

        bool interp = false;
        if (const bool *b = model::resolve_if< bool >(doc, dict, "/Interpolate"))
            interp = *b;
        else if (const bool *b = model::resolve_if< bool >(doc, dict, "/I"))
            interp = *b;
        cairo_pattern_set_filter(pat, (downscale || interp) ? CAIRO_FILTER_GOOD
                                                            : CAIRO_FILTER_NEAREST);

        if (gs().fill.a < 1.0 &&
            !ast::has(dict, "/ImageMask") && !ast::has(dict, "/IM"))
            cairo_paint_with_alpha(cr, gs().fill.a);
        else
            cairo_paint(cr);
        cairo_restore(cr);

        cairo_surface_destroy(is);
    }

    void exec_form_stream(const ast::dict_t &fdict, const ast::stream_t &fdata,
                          const ast::dict_t *fallback_res,
                          const mat_t *placement_mat,
                          const model::rect_t *clip_rect)
    {
        if (form_depth >= 16)
            return;

        const auto resolver = [this](const ast::ref_t &r) {
            return &model::fetch(doc, r);
        };
        std::string raw(fdata.begin(), fdata.end());
        const auto decoded = ypdf::stream::decode(fdict, raw, resolver);
        if (!decoded)
            return;

        std::vector< content::op_t > ops;
        if (!content::parse(decoded->data(), decoded->data() + decoded->size(), ops))
            return;

        if (cr) cairo_save(cr);
        stack.push_back(gs());
        ++form_depth;

        if (clip_rect && cr) {
            cairo_rectangle(cr, clip_rect->x1, clip_rect->y1,
                            clip_rect->x2 - clip_rect->x1,
                            clip_rect->y2 - clip_rect->y1);
            cairo_clip(cr);
        }

        if (placement_mat) {
            gs().ctm = mul(*placement_mat, gs().ctm);
            if (cr) {
                const cairo_matrix_t cm = to_cairo(*placement_mat);
                cairo_transform(cr, &cm);
            }
        }

        if (const auto *mat = model::resolve_if< ast::array_t >(doc, fdict, "/Matrix");
            mat && mat->size() == 6) {
            const mat_t m{ num((*mat)[0]), num((*mat)[1]), num((*mat)[2]),
                           num((*mat)[3]), num((*mat)[4]), num((*mat)[5]) };
            gs().ctm = mul(m, gs().ctm);
            if (cr) {
                const cairo_matrix_t cm = to_cairo(m);
                cairo_transform(cr, &cm);
            }
        }

        if (cr) {
            if (const auto *bbox = model::resolve_if< ast::array_t >(doc, fdict, "/BBox");
                bbox && bbox->size() == 4) {
                const double x1 = num((*bbox)[0]), y1 = num((*bbox)[1]);
                const double x2 = num((*bbox)[2]), y2 = num((*bbox)[3]);
                cairo_rectangle(cr, x1, y1, x2 - x1, y2 - y1);
                cairo_clip(cr);
            }
        }

        const auto *form_res =
            model::resolve_if< ast::dict_t >(doc, fdict, "/Resources");
        run(ops, form_res ? form_res : fallback_res);

        --form_depth;
        stack.pop_back();
        if (cr) cairo_restore(cr);
    }

    void exec_xobject(const ast::dict_t *resources, const ast::name_t &name)
    {
        if (!resources || form_depth >= 16 || oc_hidden_depth > 0)
            return;

        const auto *xobjs =
            model::resolve_if< ast::dict_t >(doc, *resources, "/XObject");
        if (!xobjs)
            return;

        const ast::obj_t *entry = ast::lookup(*xobjs, name);
        if (!entry)
            return;

        const auto sv = model::resolve_stream(doc, *entry);
        if (!sv)
            return;

        if (const ast::obj_t *oc = ast::lookup(*sv->dict, "/OC");
            oc && is_oc_hidden(doc, *oc, off_ocgs))
            return;

        const auto *subtype =
            model::resolve_if< ast::name_t >(doc, *sv->dict, "/Subtype");
        if (subtype && *subtype == "/Image") {
            paint_image(*sv->dict, *sv->data, resources);
            return;
        }
        if (!subtype || *subtype != "/Form") {
            if (opts.verbose && cr)
                std::fprintf(stderr, "ypdf-render: skipping XObject %s (%s)\n",
                             name.c_str(), subtype ? subtype->c_str() : "?");
            return;
        }

        exec_form_stream(*sv->dict, *sv->data, resources, nullptr, nullptr);
    }

    // Render visible page annotations (/Annots -> /AP /N) mapped from their
    // appearance Form XObject /BBox onto /Rect (ISO 32000-1 §12.5.5).
    void render_annotations(const model::page_t &page)
    {
        if (!page.dict)
            return;
        const auto *annots =
            model::resolve_if< ast::array_t >(doc, *page.dict, "/Annots");
        if (!annots)
            return;

        for (const auto &entry : *annots) {
            const auto *ad = model::resolve_if< ast::dict_t >(doc, entry);
            if (!ad)
                continue;

            // Skip Hidden (bit 2 = 0x02) and NoView (bit 6 = 0x20) annotations.
            if (const int *flags = model::resolve_if< int >(doc, *ad, "/F")) {
                if ((*flags & 0x02) || (*flags & 0x20))
                    continue;
            }
            if (const ast::obj_t *oc = ast::lookup(*ad, "/OC");
                oc && is_oc_hidden(doc, *oc, off_ocgs))
                continue;

            const auto *rect_arr =
                model::resolve_if< ast::array_t >(doc, *ad, "/Rect");
            if (!rect_arr || rect_arr->size() < 4)
                continue;
            const double rx1 = std::min(num((*rect_arr)[0]), num((*rect_arr)[2]));
            const double ry1 = std::min(num((*rect_arr)[1]), num((*rect_arr)[3]));
            const double rx2 = std::max(num((*rect_arr)[0]), num((*rect_arr)[2]));
            const double ry2 = std::max(num((*rect_arr)[1]), num((*rect_arr)[3]));
            if (rx2 <= rx1 || ry2 <= ry1)
                continue;

            const auto *ap = model::resolve_if< ast::dict_t >(doc, *ad, "/AP");
            if (!ap)
                continue;
            const ast::obj_t *n_obj = ast::lookup(*ap, "/N");
            if (!n_obj)
                continue;

            auto sv = model::resolve_stream(doc, *n_obj);
            if (!sv) {
                if (const auto *nd = model::resolve_if< ast::dict_t >(doc, *n_obj)) {
                    if (const auto *as = model::resolve_if< ast::name_t >(doc, *ad, "/AS")) {
                        if (const ast::obj_t *st_obj = ast::lookup(*nd, *as))
                            sv = model::resolve_stream(doc, *st_obj);
                    }
                }
            }
            if (!sv)
                continue;

            // Compute placement matrix A mapping Matrix(BBox) onto Rect.
            mat_t placement = translate(rx1, ry1);
            if (const auto *bbox = model::resolve_if< ast::array_t >(doc, *sv->dict, "/BBox");
                bbox && bbox->size() == 4) {
                mat_t fm = kIdentity;
                if (const auto *mat = model::resolve_if< ast::array_t >(doc, *sv->dict, "/Matrix");
                    mat && mat->size() == 6) {
                    fm = { num((*mat)[0]), num((*mat)[1]), num((*mat)[2]),
                           num((*mat)[3]), num((*mat)[4]), num((*mat)[5]) };
                }
                const model::rect_t tb = transform_rect(
                    fm, num((*bbox)[0]), num((*bbox)[1]),
                    num((*bbox)[2]), num((*bbox)[3]));
                const double tw = tb.x2 - tb.x1;
                const double th = tb.y2 - tb.y1;
                if (tw > 1e-6 && th > 1e-6) {
                    const double sx = (rx2 - rx1) / tw;
                    const double sy = (ry2 - ry1) / th;
                    placement = { sx, 0.0, 0.0, sy,
                                  rx1 - tb.x1 * sx, ry1 - tb.y1 * sy };
                }
            }

            const model::rect_t clip_r{ rx1, ry1, rx2, ry2 };
            exec_form_stream(*sv->dict, *sv->data, page.resources,
                             &placement, &clip_r);
        }
    }

    void run(const std::vector< content::op_t > &ops,
             const ast::dict_t *resources)
    {
        for (const auto &op : ops) {
            const auto &name = op.op;
            const auto &a    = op.operands;

            // --- Graphics state ---
            if (name == "q") {
                if (cr) cairo_save(cr);
                stack.push_back(gs());
            } else if (name == "Q") {
                if (stack.size() > 1) {
                    stack.pop_back();
                    if (cr) cairo_restore(cr);
                }
            } else if (name == "cm" && a.size() >= 6) {
                const mat_t m{ num(a[0]), num(a[1]), num(a[2]),
                               num(a[3]), num(a[4]), num(a[5]) };
                gs().ctm = mul(m, gs().ctm);
                if (cr) {
                    const cairo_matrix_t cm = to_cairo(m);
                    cairo_transform(cr, &cm);
                }
            } else if (name == "w" && a.size() >= 1) {
                if (cr) cairo_set_line_width(cr, std::max(0.0, num(a[0])));
            } else if (name == "J" && a.size() >= 1) {
                set_line_cap(int(num(a[0])));
            } else if (name == "j" && a.size() >= 1) {
                set_line_join(int(num(a[0])));
            } else if (name == "M" && a.size() >= 1) {
                if (cr) cairo_set_miter_limit(cr, std::max(1.0, num(a[0])));
            } else if (name == "d" && a.size() >= 2) {
                if (cr) {
                    if (const auto *arr = ast::get_if< ast::array_t >(a[0])) {
                        std::vector< double > dashes;
                        dashes.reserve(arr->size());
                        for (const auto &e : *arr)
                            dashes.push_back(std::max(0.0, num(e)));
                        cairo_set_dash(cr, dashes.data(), int(dashes.size()),
                                       num(a[1]));
                    }
                }
            } else if (name == "gs" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    apply_extgstate(resources, *n);

            // --- Text object & positioning ---
            } else if (name == "BT") {
                tm = tlm = kIdentity;
                clear_text_clip();
            } else if (name == "ET") {
                apply_text_clip();
            } else if (name == "Tf" && a.size() >= 2) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    select_font(resources, *n, num(a[1]));
            } else if (name == "Tc" && a.size() >= 1) {
                gs().char_space = num(a[0]);
            } else if (name == "Tw" && a.size() >= 1) {
                gs().word_space = num(a[0]);
            } else if (name == "Tz" && a.size() >= 1) {
                gs().h_scale = num(a[0]) / 100.0;
            } else if (name == "TL" && a.size() >= 1) {
                gs().leading = num(a[0]);
            } else if (name == "Ts" && a.size() >= 1) {
                gs().rise = num(a[0]);
            } else if (name == "Tr" && a.size() >= 1) {
                gs().render_mode = int(num(a[0]));
            } else if (name == "Tm" && a.size() >= 6) {
                tm = tlm = { num(a[0]), num(a[1]), num(a[2]),
                             num(a[3]), num(a[4]), num(a[5]) };
            } else if (name == "Td" && a.size() >= 2) {
                tlm = mul(translate(num(a[0]), num(a[1])), tlm);
                tm = tlm;
            } else if (name == "TD" && a.size() >= 2) {
                const double tx = num(a[0]), ty = num(a[1]);
                gs().leading = -ty;
                tlm = mul(translate(tx, ty), tlm);
                tm = tlm;
            } else if (name == "T*") {
                tlm = mul(translate(0.0, -gs().leading), tlm);
                tm = tlm;
            } else if (name == "Tj" && a.size() >= 1) {
                if (const auto *s = ast::get_if< ast::string_t >(a[0]))
                    show_string(*s, resources);
            } else if (name == "'" && a.size() >= 1) {
                tlm = mul(translate(0.0, -gs().leading), tlm);
                tm = tlm;
                if (const auto *s = ast::get_if< ast::string_t >(a[0]))
                    show_string(*s, resources);
            } else if (name == "\"" && a.size() >= 3) {
                gs().word_space = num(a[0]);
                gs().char_space = num(a[1]);
                tlm = mul(translate(0.0, -gs().leading), tlm);
                tm = tlm;
                if (const auto *s = ast::get_if< ast::string_t >(a[2]))
                    show_string(*s, resources);
            } else if (name == "TJ" && a.size() >= 1) {
                if (const auto *arr = ast::get_if< ast::array_t >(a[0])) {
                    for (const auto &elem : *arr) {
                        if (const auto *s = ast::get_if< ast::string_t >(elem)) {
                            show_string(*s, resources);
                        } else if (ast::is< int >(elem) || ast::is< double >(elem)) {
                            const double dx =
                                -(num(elem) / 1000.0) * gs().font_size * gs().h_scale;
                            tm = mul(translate(dx, 0.0), tm);
                        }
                    }
                }

            // --- Type 3 glyph metrics ---
            } else if (name == "d0") {
                // Colored Type 3 glyph: allow color operators.
            } else if (name == "d1") {
                // Uncolored Type 3 glyph: ignore color ops, use enclosing text color.
                uncolored_context = true;

            // --- Colors ---
            } else if (name == "g" && a.size() >= 1) {
                if (!uncolored_context) {
                    const double v = std::clamp(num(a[0]), 0.0, 1.0);
                    gs().fill_cs = make_device_cs(cs_state_t::kind_t::gray);
                    gs().fill_pat = pattern_src_t{};
                    gs().fill = { v, v, v, gs().fill.a };
                }
            } else if (name == "G" && a.size() >= 1) {
                if (!uncolored_context) {
                    const double v = std::clamp(num(a[0]), 0.0, 1.0);
                    gs().stroke_cs = make_device_cs(cs_state_t::kind_t::gray);
                    gs().stroke_pat = pattern_src_t{};
                    gs().stroke = { v, v, v, gs().stroke.a };
                }
            } else if (name == "rg" && a.size() >= 3) {
                if (!uncolored_context) {
                    gs().fill_cs = make_device_cs(cs_state_t::kind_t::rgb);
                    gs().fill_pat = pattern_src_t{};
                    gs().fill = { std::clamp(num(a[0]), 0.0, 1.0),
                                  std::clamp(num(a[1]), 0.0, 1.0),
                                  std::clamp(num(a[2]), 0.0, 1.0), gs().fill.a };
                }
            } else if (name == "RG" && a.size() >= 3) {
                if (!uncolored_context) {
                    gs().stroke_cs = make_device_cs(cs_state_t::kind_t::rgb);
                    gs().stroke_pat = pattern_src_t{};
                    gs().stroke = { std::clamp(num(a[0]), 0.0, 1.0),
                                    std::clamp(num(a[1]), 0.0, 1.0),
                                    std::clamp(num(a[2]), 0.0, 1.0), gs().stroke.a };
                }
            } else if (name == "k" && a.size() >= 4) {
                if (!uncolored_context) {
                    gs().fill_cs = make_device_cs(cs_state_t::kind_t::cmyk);
                    gs().fill_pat = pattern_src_t{};
                    gs().fill = cmyk_to_rgb(num(a[0]), num(a[1]), num(a[2]), num(a[3]),
                                            gs().fill.a);
                }
            } else if (name == "K" && a.size() >= 4) {
                if (!uncolored_context) {
                    gs().stroke_cs = make_device_cs(cs_state_t::kind_t::cmyk);
                    gs().stroke_pat = pattern_src_t{};
                    gs().stroke = cmyk_to_rgb(num(a[0]), num(a[1]), num(a[2]), num(a[3]),
                                              gs().stroke.a);
                }
            } else if (name == "cs" && a.size() >= 1) {
                if (!uncolored_context) {
                    gs().fill_cs = resolve_cs_state(doc, a[0], resources);
                    gs().fill_pat = pattern_src_t{};
                }
            } else if (name == "CS" && a.size() >= 1) {
                if (!uncolored_context) {
                    gs().stroke_cs = resolve_cs_state(doc, a[0], resources);
                    gs().stroke_pat = pattern_src_t{};
                }
            } else if (name == "sc" || name == "scn") {
                if (!uncolored_context)
                    apply_scn(a, gs().fill_cs, gs().fill, gs().fill_pat, resources);
            } else if (name == "SC" || name == "SCN") {
                if (!uncolored_context)
                    apply_scn(a, gs().stroke_cs, gs().stroke, gs().stroke_pat, resources);

            // --- Path construction ---
            } else if (name == "m" && a.size() >= 2) {
                if (cr) cairo_move_to(cr, num(a[0]), num(a[1]));
            } else if (name == "l" && a.size() >= 2) {
                if (cr) cairo_line_to(cr, num(a[0]), num(a[1]));
            } else if (name == "c" && a.size() >= 6) {
                if (cr) cairo_curve_to(cr, num(a[0]), num(a[1]), num(a[2]),
                                       num(a[3]), num(a[4]), num(a[5]));
            } else if (name == "v" && a.size() >= 4) {
                if (cr) {
                    double cx = 0, cy = 0;
                    if (cairo_has_current_point(cr))
                        cairo_get_current_point(cr, &cx, &cy);
                    cairo_curve_to(cr, cx, cy, num(a[0]), num(a[1]),
                                   num(a[2]), num(a[3]));
                }
            } else if (name == "y" && a.size() >= 4) {
                if (cr) cairo_curve_to(cr, num(a[0]), num(a[1]), num(a[2]),
                                       num(a[3]), num(a[2]), num(a[3]));
            } else if (name == "h") {
                if (cr) cairo_close_path(cr);
            } else if (name == "re" && a.size() >= 4) {
                if (cr) cairo_rectangle(cr, num(a[0]), num(a[1]), num(a[2]), num(a[3]));

            // --- Clipping ---
            } else if (name == "W") {
                pending_clip = clip_mode_t::nonzero;
            } else if (name == "W*") {
                pending_clip = clip_mode_t::evenodd;

            // --- Path painting ---
            } else if (name == "S") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "s") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_close_path(cr); set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "f" || name == "F") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                    set_fill(); cairo_fill_preserve(cr);
                }
                finish_path();
            } else if (name == "f*") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                    set_fill(); cairo_fill_preserve(cr);
                }
                finish_path();
            } else if (name == "B") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "B*") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "b") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_close_path(cr);
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "b*") {
                if (cr && oc_hidden_depth == 0) {
                    smask_scope_t sm(cr, gs().smask.get());
                    cairo_close_path(cr);
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "n") {
                finish_path();

            // --- Shadings ---
            } else if (name == "sh" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    paint_shading(resources, *n);

            // --- XObjects & Inline images ---
            } else if (name == "Do" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    exec_xobject(resources, *n);
            } else if (name == "BI" && a.size() >= 2) {
                const auto *idict = ast::get_if< ast::dict_t >(a[0]);
                const auto *idata = ast::get_if< ast::stream_t >(a[1]);
                if (idict && idata)
                    paint_image(*idict, *idata, resources);

            // --- Marked content (honouring /OC Optional Content layers) ---
            } else if (name == "BMC") {
                oc_stack.push_back(false);
            } else if (name == "BDC") {
                bool hid = false;
                if (a.size() >= 2) {
                    if (const auto *tag = ast::get_if< ast::name_t >(a[0]);
                        tag && *tag == "/OC") {
                        if (const auto *prop_name = ast::get_if< ast::name_t >(a[1])) {
                            if (resources) {
                                if (const auto *props = model::resolve_if< ast::dict_t >(
                                        doc, *resources, "/Properties")) {
                                    if (const ast::obj_t *oc = ast::lookup(*props, *prop_name))
                                        hid = is_oc_hidden(doc, *oc, off_ocgs);
                                }
                            }
                        } else {
                            hid = is_oc_hidden(doc, a[1], off_ocgs);
                        }
                    }
                }
                oc_stack.push_back(hid);
                if (hid)
                    ++oc_hidden_depth;
            } else if (name == "EMC") {
                if (!oc_stack.empty()) {
                    if (oc_stack.back() && oc_hidden_depth > 0)
                        --oc_hidden_depth;
                    oc_stack.pop_back();
                }
            } else if (name == "MP" || name == "DP" || name == "BX" ||
                       name == "EX" || name == "ri" || name == "i") {
                // no-op
            } else if (opts.verbose && cr) {
                std::fprintf(stderr, "ypdf-render: unimplemented op '%s'\n",
                             name.c_str());
            }
        }
    }
};

std::string
ascii_lower(const std::string &s)
{
    std::string out = s;
    for (char &c : out)
        c = char(std::tolower(static_cast< unsigned char >(c)));
    return out;
}

// Merge horizontally adjacent glyph rects that sit on the same line into clean
// highlight rectangles.
std::vector< model::rect_t >
merge_line_rects(const std::vector< model::rect_t > &in)
{
    std::vector< model::rect_t > out;
    for (const auto &r : in) {
        if (!out.empty()) {
            auto &prev = out.back();
            const double ph = std::max(1.0, prev.y2 - prev.y1);
            const double rh = std::max(1.0, r.y2 - r.y1);
            const bool same_line =
                std::abs(prev.y1 - r.y1) < 0.5 * std::max(ph, rh) &&
                std::abs(prev.y2 - r.y2) < 0.5 * std::max(ph, rh) &&
                r.x1 <= prev.x2 + 1.5 * std::max(ph, rh) &&
                r.x2 >= prev.x1 - 1.5 * std::max(ph, rh);
            if (same_line) {
                prev.x1 = std::min(prev.x1, r.x1);
                prev.y1 = std::min(prev.y1, r.y1);
                prev.x2 = std::max(prev.x2, r.x2);
                prev.y2 = std::max(prev.y2, r.y2);
                continue;
            }
        }
        out.push_back(r);
    }
    return out;
}

} // namespace

surface_t
render_page(model::doc_t &doc, const model::page_t &page, const options_t &opts,
            font_cache_t *fonts_ptr, const std::vector< highlight_t > *highlights)
{
    const auto box = model::effective_crop_box(page);
    if (!box)
        return {};

    const double pw = box->x2 - box->x1;
    const double ph = box->y2 - box->y1;
    if (pw <= 0.0 || ph <= 0.0)
        return {};

    const double s = std::clamp(opts.dpi, 18.0, 600.0) / 72.0;
    const int rot = (((page.rotate + opts.extra_rotate) % 360) + 360) % 360;
    const bool swapped = (rot == 90 || rot == 270);

    const int w = std::clamp(int(std::lround((swapped ? ph : pw) * s)), 1, 16384);
    const int h = std::clamp(int(std::lround((swapped ? pw : ph) * s)), 1, 16384);

    surface_t out;
    out.width  = w;
    out.height = h;
    out.stride = w * 4;
    out.pixels.resize(size_t(w) * size_t(h));

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        reinterpret_cast< unsigned char * >(out.pixels.data()),
        CAIRO_FORMAT_ARGB32, w, h, out.stride);
    cairo_t *cr = cairo_create(cs);

    // Opaque white page background.
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);

    // PDF user space -> Cairo device space (exact affine matrix per rotation).
    cairo_matrix_t m;
    switch (rot) {
    case 90:
        m = { 0.0, s, s, 0.0, -box->y1 * s, -box->x1 * s };
        break;
    case 180:
        m = { -s, 0.0, 0.0, s, box->x2 * s, -box->y1 * s };
        break;
    case 270:
        m = { 0.0, -s, -s, 0.0, box->y2 * s, box->x2 * s };
        break;
    default:
        m = { s, 0.0, 0.0, -s, -box->x1 * s, box->y2 * s };
        break;
    }
    cairo_transform(cr, &m);

    // Default PDF graphics state (1 pt black stroke, miter limit 10).
    cairo_set_line_width(cr, 1.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
    cairo_set_miter_limit(cr, 10.0);

    font_cache_t local_fonts;
    font_cache_t &fc = fonts_ptr ? *fonts_ptr : local_fonts;
    const auto off_ocgs = collect_off_ocgs(doc);

    if (const auto bytes = model::contents(doc, page)) {
        std::vector< content::op_t > ops;
        if (content::parse(bytes->data(), bytes->data() + bytes->size(), ops)) {
            cairo_save(cr);
            gfx_t gfx(doc, fc, cr, nullptr, opts, off_ocgs, w, h);
            gfx.run(ops, page.resources);
            cairo_restore(cr);
        }
    }

    // Draw visible annotation appearances (/Annots -> /AP /N).
    {
        cairo_save(cr);
        gfx_t gfx(doc, fc, cr, nullptr, opts, off_ocgs, w, h);
        gfx.render_annotations(page);
        cairo_restore(cr);
    }

    // Overlay search highlight boxes in PDF user space (auto-follows zoom/rot).
    if (highlights && !highlights->empty()) {
        for (const auto &hl : *highlights) {
            if (hl.active)
                cairo_set_source_rgba(cr, 1.0, 0.55, 0.0, 0.45);
            else
                cairo_set_source_rgba(cr, 1.0, 0.90, 0.10, 0.35);

            const double pad = 1.5;
            cairo_rectangle(cr, hl.rect.x1 - pad, hl.rect.y1 - pad,
                            (hl.rect.x2 - hl.rect.x1) + 2 * pad,
                            (hl.rect.y2 - hl.rect.y1) + 2 * pad);
            cairo_fill(cr);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    return out;
}

page_text_t
extract_page_text(model::doc_t &doc, const model::page_t &page,
                  font_cache_t &fonts)
{
    page_text_t out;
    options_t opts;

    const auto off_ocgs = collect_off_ocgs(doc);

    if (const auto bytes = model::contents(doc, page)) {
        std::vector< content::op_t > ops;
        if (content::parse(bytes->data(), bytes->data() + bytes->size(), ops)) {
            gfx_t gfx(doc, fonts, nullptr, &out, opts, off_ocgs);
            gfx.run(ops, page.resources);
            gfx.render_annotations(page);
        }
    } else {
        gfx_t gfx(doc, fonts, nullptr, &out, opts, off_ocgs);
        gfx.render_annotations(page);
    }

    return out;
}

std::vector< search_hit_t >
search_document(model::doc_t &doc, const std::vector< model::page_t > &pages,
                font_cache_t &fonts, const std::string &query)
{
    std::vector< search_hit_t > hits;
    if (query.empty())
        return hits;

    const std::string needle = ascii_lower(query);

    for (size_t pi = 0; pi < pages.size(); ++pi) {
        const page_text_t pt = extract_page_text(doc, pages[pi], fonts);
        if (pt.text.empty())
            continue;

        const std::string hay = ascii_lower(pt.text);
        size_t pos = 0;

        while ((pos = hay.find(needle, pos)) != std::string::npos) {
            const size_t end = pos + needle.size();
            std::vector< model::rect_t > raw;

            for (const auto &g : pt.glyphs) {
                const size_t g_end = g.byte_start + g.byte_len;
                if (g_end > pos && g.byte_start < end)
                    raw.push_back(g.rect);
            }

            if (!raw.empty())
                hits.push_back(search_hit_t{ int(pi), merge_line_rects(raw) });

            pos = end;
        }
    }

    return hits;
}

bool
write_png(const surface_t &surf, const char *path)
{
    if (surf.empty())
        return false;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        const_cast< unsigned char * >(
            reinterpret_cast< const unsigned char * >(surf.pixels.data())),
        CAIRO_FORMAT_ARGB32, surf.width, surf.height, surf.stride);

    const cairo_status_t st = cairo_surface_write_to_png(cs, path);
    cairo_surface_destroy(cs);
    return st == CAIRO_STATUS_SUCCESS;
}

namespace {

void
append_utf8_cp(std::string &out, uint32_t cp)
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

// Decode a PDF text string (ISO 32000-1 §7.9.2.2): UTF-16BE (FE FF), UTF-8
// (EF BB BF), or PDFDocEncoding -> UTF-8.
std::string
decode_pdf_text_string(const ast::string_t &raw_lexeme)
{
    const std::string b = ast::decode_string(raw_lexeme);
    if (b.empty())
        return {};

    const auto u8 = [&](size_t i) { return static_cast< unsigned char >(b[i]); };

    if (b.size() >= 3 && u8(0) == 0xef && u8(1) == 0xbb && u8(2) == 0xbf)
        return b.substr(3);

    if (b.size() >= 2 && u8(0) == 0xfe && u8(1) == 0xff) {
        std::string out;
        for (size_t i = 2; i + 1 < b.size(); i += 2) {
            uint32_t w1 = (uint32_t(u8(i)) << 8) | u8(i + 1);
            if (w1 >= 0xd800u && w1 <= 0xdbffu && i + 3 < b.size()) {
                uint32_t w2 = (uint32_t(u8(i + 2)) << 8) | u8(i + 3);
                if (w2 >= 0xdc00u && w2 <= 0xdfffu) {
                    append_utf8_cp(out, 0x10000u + ((w1 - 0xd800u) << 10) + (w2 - 0xdc00u));
                    i += 2;
                    continue;
                }
            }
            append_utf8_cp(out, w1);
        }
        return out;
    }

    // PDFDocEncoding 0x80..0x9F (Annex D.2).
    static constexpr uint32_t kPdfDoc80[32] = {
        0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044,
        0x2039, 0x203A, 0x2212, 0x2030, 0x201E, 0x201C, 0x201D, 0x2018,
        0x2019, 0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141, 0x0152, 0x0160,
        0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0x0000,
    };

    std::string out;
    out.reserve(b.size());
    for (size_t i = 0; i < b.size(); ++i) {
        const unsigned char c = u8(i);
        if (c < 0x80u) {
            out.push_back(char(c));
        } else if (c < 0xa0u) {
            if (kPdfDoc80[c - 0x80u])
                append_utf8_cp(out, kPdfDoc80[c - 0x80u]);
        } else if (c == 0xa0u) {
            append_utf8_cp(out, 0x20ACu);
        } else {
            append_utf8_cp(out, c);
        }
    }
    return out;
}

struct dest_resolver_t
{
    model::doc_t &doc;
    std::unordered_map< int, int > page_by_num;
    std::unordered_map< const ast::dict_t *, int > page_by_ptr;
    const ast::dict_t *legacy_dests = nullptr;
    const ast::dict_t *names_dests  = nullptr;
    int num_pages = 0;

    dest_resolver_t(model::doc_t &d, const std::vector< model::page_t > &pages)
        : doc(d), num_pages(int(pages.size()))
    {
        for (size_t i = 0; i < pages.size(); ++i) {
            if (pages[i].ref.num > 0)
                page_by_num[pages[i].ref.num] = int(i);
            if (pages[i].dict)
                page_by_ptr[pages[i].dict] = int(i);
        }
        if (const auto *cat = model::resolve_if< ast::dict_t >(doc, doc.trailer, "/Root")) {
            legacy_dests = model::resolve_if< ast::dict_t >(doc, *cat, "/Dests");
            if (const auto *names = model::resolve_if< ast::dict_t >(doc, *cat, "/Names"))
                names_dests = model::resolve_if< ast::dict_t >(doc, *names, "/Dests");
        }
    }

    const ast::obj_t *lookup_name_tree(const ast::dict_t &node,
                                       const std::string &key, int depth = 0)
    {
        if (depth > 32)
            return nullptr;

        if (const auto *lim = model::resolve_if< ast::array_t >(doc, node, "/Limits");
            lim && lim->size() >= 2) {
            const auto *lo = model::resolve_if< ast::string_t >(doc, (*lim)[0]);
            const auto *hi = model::resolve_if< ast::string_t >(doc, (*lim)[1]);
            if (lo && hi) {
                const std::string lo_s = ast::decode_string(*lo);
                const std::string hi_s = ast::decode_string(*hi);
                if (key < lo_s || key > hi_s)
                    return nullptr;
            }
        }

        if (const auto *arr = model::resolve_if< ast::array_t >(doc, node, "/Names")) {
            for (size_t i = 0; i + 1 < arr->size(); i += 2) {
                if (const auto *k = model::resolve_if< ast::string_t >(doc, (*arr)[i])) {
                    if (ast::decode_string(*k) == key)
                        return &(*arr)[i + 1];
                }
            }
        }

        if (const auto *kids = model::resolve_if< ast::array_t >(doc, node, "/Kids")) {
            for (const auto &kid : *kids) {
                if (const auto *kd = model::resolve_if< ast::dict_t >(doc, kid)) {
                    if (const ast::obj_t *hit = lookup_name_tree(*kd, key, depth + 1))
                        return hit;
                }
            }
        }

        return nullptr;
    }

    int resolve_dest(const ast::obj_t &dest_obj, int depth = 0)
    {
        if (depth > 8)
            return -1;

        const ast::obj_t *r = model::resolve(doc, dest_obj);
        if (!r)
            return -1;

        if (const auto *arr = ast::get_if< ast::array_t >(*r)) {
            if (arr->empty())
                return -1;
            if (const auto *pref = ast::get_if< ast::ref_t >((*arr)[0])) {
                auto it = page_by_num.find(pref->num);
                if (it != page_by_num.end())
                    return it->second;
            }
            if (const auto *pdict = model::resolve_if< ast::dict_t >(doc, (*arr)[0])) {
                auto it = page_by_ptr.find(pdict);
                if (it != page_by_ptr.end())
                    return it->second;
            }
            if (const int *idx = ast::get_if< int >((*arr)[0])) {
                if (*idx >= 0 && *idx < num_pages)
                    return *idx;
            }
            return -1;
        }

        if (const auto *d = ast::get_if< ast::dict_t >(*r)) {
            if (const ast::obj_t *sub = ast::lookup(*d, "/D"))
                return resolve_dest(*sub, depth + 1);
            return -1;
        }

        // Named destination (string or name).
        std::string key;
        std::string name_key;
        if (const auto *s = ast::get_if< ast::string_t >(*r)) {
            key = ast::decode_string(*s);
            name_key = "/" + key;
        } else if (const auto *n = ast::get_if< ast::name_t >(*r)) {
            name_key = *n;
            key = (!n->empty() && (*n)[0] == '/') ? n->substr(1) : std::string(*n);
        } else {
            return -1;
        }

        if (legacy_dests) {
            if (const ast::obj_t *hit = ast::lookup(*legacy_dests, name_key))
                return resolve_dest(*hit, depth + 1);
        }
        if (names_dests) {
            if (const ast::obj_t *hit = lookup_name_tree(*names_dests, key))
                return resolve_dest(*hit, depth + 1);
        }
        return -1;
    }

    int resolve_entry(const ast::dict_t &entry)
    {
        if (const ast::obj_t *dest = ast::lookup(entry, "/Dest"))
            return resolve_dest(*dest);
        if (const auto *act = model::resolve_if< ast::dict_t >(doc, entry, "/A")) {
            if (const auto *s = model::resolve_if< ast::name_t >(doc, *act, "/S");
                s && *s == "/GoTo") {
                if (const ast::obj_t *d = ast::lookup(*act, "/D"))
                    return resolve_dest(*d);
            }
        }
        return -1;
    }
};

void
walk_outline_siblings(model::doc_t &doc, dest_resolver_t &dr,
                      const ast::obj_t *cur, int depth,
                      std::unordered_set< const ast::dict_t * > &visited,
                      std::vector< outline_item_t > &out)
{
    if (depth > 16 || out.size() >= 8192)
        return;

    while (cur && out.size() < 8192) {
        const auto *d = model::resolve_if< ast::dict_t >(doc, *cur);
        if (!d || !visited.insert(d).second)
            break;

        outline_item_t item;
        item.depth    = depth;
        item.page_idx = dr.resolve_entry(*d);
        if (const auto *t = model::resolve_if< ast::string_t >(doc, *d, "/Title"))
            item.title = decode_pdf_text_string(*t);
        if (!item.title.empty() || item.page_idx >= 0)
            out.push_back(std::move(item));

        if (const ast::obj_t *first = ast::lookup(*d, "/First"))
            walk_outline_siblings(doc, dr, first, depth + 1, visited, out);

        cur = ast::lookup(*d, "/Next");
    }
}

} // namespace

std::vector< outline_item_t >
extract_outline(model::doc_t &doc, const std::vector< model::page_t > &pages)
{
    std::vector< outline_item_t > out;
    const auto *cat = model::resolve_if< ast::dict_t >(doc, doc.trailer, "/Root");
    if (!cat)
        return out;
    const auto *root = model::resolve_if< ast::dict_t >(doc, *cat, "/Outlines");
    if (!root)
        return out;

    dest_resolver_t dr(doc, pages);
    std::unordered_set< const ast::dict_t * > visited;
    visited.insert(root);
    if (const ast::obj_t *first = ast::lookup(*root, "/First"))
        walk_outline_siblings(doc, dr, first, 0, visited, out);
    return out;
}

std::vector< link_t >
extract_page_links(model::doc_t &doc, const model::page_t &page,
                   const std::vector< model::page_t > &pages)
{
    std::vector< link_t > out;
    if (!page.dict)
        return out;
    const auto *annots =
        model::resolve_if< ast::array_t >(doc, *page.dict, "/Annots");
    if (!annots)
        return out;

    dest_resolver_t dr(doc, pages);

    for (const auto &entry : *annots) {
        const auto *ad = model::resolve_if< ast::dict_t >(doc, entry);
        if (!ad)
            continue;
        const auto *sub = model::resolve_if< ast::name_t >(doc, *ad, "/Subtype");
        if (!sub || *sub != "/Link")
            continue;

        const int target = dr.resolve_entry(*ad);
        if (target < 0)
            continue;

        const auto *rect_arr =
            model::resolve_if< ast::array_t >(doc, *ad, "/Rect");
        if (!rect_arr || rect_arr->size() < 4)
            continue;

        model::rect_t r{
            std::min(num((*rect_arr)[0]), num((*rect_arr)[2])),
            std::min(num((*rect_arr)[1]), num((*rect_arr)[3])),
            std::max(num((*rect_arr)[0]), num((*rect_arr)[2])),
            std::max(num((*rect_arr)[1]), num((*rect_arr)[3]))
        };
        if (r.x2 > r.x1 && r.y2 > r.y1)
            out.push_back(link_t{ r, target });
    }

    return out;
}

} // namespace ypdf::render
