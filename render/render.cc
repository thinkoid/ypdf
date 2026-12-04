// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include "render.hh"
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
#include <string>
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

struct gstate_t
{
    mat_t       ctm       = kIdentity;
    rgba_t      fill{ 0, 0, 0, 1 };
    rgba_t      stroke{ 0, 0, 0, 1 };
    std::string fill_cs   = "/DeviceGray";
    std::string stroke_cs = "/DeviceGray";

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

void
apply_color_components(const std::vector< ast::obj_t > &args,
                       const std::string &cs, rgba_t &dst)
{
    size_t n = 0;
    while (n < args.size() &&
           (ast::is< int >(args[n]) || ast::is< double >(args[n])))
        ++n;

    if (cs == "/DeviceGray" || n == 1) {
        if (n >= 1) {
            const double v = std::clamp(num(args[0]), 0.0, 1.0);
            dst = { v, v, v, dst.a };
        }
    } else if (cs == "/DeviceRGB" || n == 3) {
        if (n >= 3) {
            dst = { std::clamp(num(args[0]), 0.0, 1.0),
                    std::clamp(num(args[1]), 0.0, 1.0),
                    std::clamp(num(args[2]), 0.0, 1.0), dst.a };
        }
    } else if (cs == "/DeviceCMYK" || n >= 4) {
        if (n >= 4)
            dst = cmyk_to_rgb(num(args[0]), num(args[1]),
                              num(args[2]), num(args[3]), dst.a);
    }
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
    std::vector< gstate_t >         stack;
    std::vector< bool >             oc_stack; // true when BDC entered a hidden OC layer
    int                             oc_hidden_depth = 0;
    clip_mode_t                     pending_clip = clip_mode_t::none;
    int                             form_depth   = 0;

    // Text object matrices (reset by BT).
    mat_t tm  = kIdentity;
    mat_t tlm = kIdentity;

    // Previous glyph position in user space for word/line break detection.
    bool   have_prev_glyph = false;
    double prev_x2 = 0.0, prev_y = 0.0, prev_em = 0.0;

    gfx_t(model::doc_t &d, font_cache_t &fc, cairo_t *c, page_text_t *to,
          const options_t &o, const std::unordered_set< int > &off)
        : doc(d), fonts(fc), cr(c), text_out(to), opts(o), off_ocgs(off)
    {
        stack.push_back(gstate_t{});
    }

    gstate_t &gs() { return stack.back(); }

    void set_fill()
    {
        const auto &c = gs().fill;
        cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
    }

    void set_stroke()
    {
        const auto &c = gs().stroke;
        cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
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
        }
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

    void show_string(const ast::string_t &raw_lexeme)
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

            if (cr && f->cairo_face && g.gid != 0 && gs().render_mode != 3)
                batch.push_back(cairo_glyph_t{ g.gid, local_x, 0.0 });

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
            cairo_save(cr);
            const cairo_matrix_t cm = to_cairo(t_glyph);
            cairo_transform(cr, &cm);
            cairo_set_font_face(cr, f->cairo_face);
            // Negative yy flips Cairo's Y-down glyph coords to match PDF Y-up.
            const cairo_matrix_t fm{ fs * hs, 0.0, 0.0, -fs, 0.0, 0.0 };
            cairo_set_font_matrix(cr, &fm);

            const int mode = gs().render_mode;
            const bool do_fill   = (mode == 0 || mode == 2 || mode == 4 || mode == 6);
            const bool do_stroke = (mode == 1 || mode == 2 || mode == 5 || mode == 6);

            if (do_fill && !do_stroke) {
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

        const auto resolver = [this](const ast::ref_t &r) {
            return &model::fetch(doc, r);
        };
        std::string raw(sv->data->begin(), sv->data->end());
        const auto decoded = ypdf::stream::decode(*sv->dict, raw, resolver);
        if (!decoded)
            return;

        std::vector< content::op_t > ops;
        if (!content::parse(decoded->data(), decoded->data() + decoded->size(), ops))
            return;

        if (cr) cairo_save(cr);
        stack.push_back(gs());
        ++form_depth;

        if (const auto *mat = model::resolve_if< ast::array_t >(doc, *sv->dict, "/Matrix");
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
            if (const auto *bbox = model::resolve_if< ast::array_t >(doc, *sv->dict, "/BBox");
                bbox && bbox->size() == 4) {
                const double x1 = num((*bbox)[0]), y1 = num((*bbox)[1]);
                const double x2 = num((*bbox)[2]), y2 = num((*bbox)[3]);
                cairo_rectangle(cr, x1, y1, x2 - x1, y2 - y1);
                cairo_clip(cr);
            }
        }

        const auto *form_res =
            model::resolve_if< ast::dict_t >(doc, *sv->dict, "/Resources");
        run(ops, form_res ? form_res : resources);

        --form_depth;
        stack.pop_back();
        if (cr) cairo_restore(cr);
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
            } else if (name == "ET") {
                // end text object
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
                    show_string(*s);
            } else if (name == "'" && a.size() >= 1) {
                tlm = mul(translate(0.0, -gs().leading), tlm);
                tm = tlm;
                if (const auto *s = ast::get_if< ast::string_t >(a[0]))
                    show_string(*s);
            } else if (name == "\"" && a.size() >= 3) {
                gs().word_space = num(a[0]);
                gs().char_space = num(a[1]);
                tlm = mul(translate(0.0, -gs().leading), tlm);
                tm = tlm;
                if (const auto *s = ast::get_if< ast::string_t >(a[2]))
                    show_string(*s);
            } else if (name == "TJ" && a.size() >= 1) {
                if (const auto *arr = ast::get_if< ast::array_t >(a[0])) {
                    for (const auto &elem : *arr) {
                        if (const auto *s = ast::get_if< ast::string_t >(elem)) {
                            show_string(*s);
                        } else if (ast::is< int >(elem) || ast::is< double >(elem)) {
                            const double dx =
                                -(num(elem) / 1000.0) * gs().font_size * gs().h_scale;
                            tm = mul(translate(dx, 0.0), tm);
                        }
                    }
                }

            // --- Colors ---
            } else if (name == "g" && a.size() >= 1) {
                const double v = std::clamp(num(a[0]), 0.0, 1.0);
                gs().fill_cs = "/DeviceGray";
                gs().fill = { v, v, v, gs().fill.a };
            } else if (name == "G" && a.size() >= 1) {
                const double v = std::clamp(num(a[0]), 0.0, 1.0);
                gs().stroke_cs = "/DeviceGray";
                gs().stroke = { v, v, v, gs().stroke.a };
            } else if (name == "rg" && a.size() >= 3) {
                gs().fill_cs = "/DeviceRGB";
                gs().fill = { std::clamp(num(a[0]), 0.0, 1.0),
                              std::clamp(num(a[1]), 0.0, 1.0),
                              std::clamp(num(a[2]), 0.0, 1.0), gs().fill.a };
            } else if (name == "RG" && a.size() >= 3) {
                gs().stroke_cs = "/DeviceRGB";
                gs().stroke = { std::clamp(num(a[0]), 0.0, 1.0),
                                std::clamp(num(a[1]), 0.0, 1.0),
                                std::clamp(num(a[2]), 0.0, 1.0), gs().stroke.a };
            } else if (name == "k" && a.size() >= 4) {
                gs().fill_cs = "/DeviceCMYK";
                gs().fill = cmyk_to_rgb(num(a[0]), num(a[1]), num(a[2]), num(a[3]),
                                        gs().fill.a);
            } else if (name == "K" && a.size() >= 4) {
                gs().stroke_cs = "/DeviceCMYK";
                gs().stroke = cmyk_to_rgb(num(a[0]), num(a[1]), num(a[2]), num(a[3]),
                                          gs().stroke.a);
            } else if (name == "cs" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    gs().fill_cs = *n;
            } else if (name == "CS" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    gs().stroke_cs = *n;
            } else if (name == "sc" || name == "scn") {
                apply_color_components(a, gs().fill_cs, gs().fill);
            } else if (name == "SC" || name == "SCN") {
                apply_color_components(a, gs().stroke_cs, gs().stroke);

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
                if (cr && oc_hidden_depth == 0) { set_stroke(); cairo_stroke_preserve(cr); }
                finish_path();
            } else if (name == "s") {
                if (cr && oc_hidden_depth == 0) { cairo_close_path(cr); set_stroke(); cairo_stroke_preserve(cr); }
                finish_path();
            } else if (name == "f" || name == "F") {
                if (cr && oc_hidden_depth == 0) { cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING); set_fill(); cairo_fill_preserve(cr); }
                finish_path();
            } else if (name == "f*") {
                if (cr && oc_hidden_depth == 0) { cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD); set_fill(); cairo_fill_preserve(cr); }
                finish_path();
            } else if (name == "B") {
                if (cr && oc_hidden_depth == 0) {
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "B*") {
                if (cr && oc_hidden_depth == 0) {
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "b") {
                if (cr && oc_hidden_depth == 0) {
                    cairo_close_path(cr);
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "b*") {
                if (cr && oc_hidden_depth == 0) {
                    cairo_close_path(cr);
                    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                    set_fill(); cairo_fill_preserve(cr);
                    set_stroke(); cairo_stroke_preserve(cr);
                }
                finish_path();
            } else if (name == "n") {
                finish_path();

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
            gfx_t gfx(doc, fc, cr, nullptr, opts, off_ocgs);
            gfx.run(ops, page.resources);
            cairo_restore(cr);
        }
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
        }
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

} // namespace ypdf::render
