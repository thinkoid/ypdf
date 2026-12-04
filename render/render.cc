// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#include "render.hh"

#include <ypdf/content/parse.hh>
#include <ypdf/stream/decode.hh>

#include <cairo/cairo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace ypdf::render {

namespace ast     = ypdf::parser::ast;
namespace content = ypdf::content;
namespace model   = ypdf::model;

namespace {

struct rgba_t
{
    double r = 0, g = 0, b = 0, a = 1;
};

struct gstate_t
{
    rgba_t      fill{ 0, 0, 0, 1 };
    rgba_t      stroke{ 0, 0, 0, 1 };
    std::string fill_cs   = "/DeviceGray";
    std::string stroke_cs = "/DeviceGray";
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
    // Count leading numeric operands (SCN/scn may carry a trailing pattern name).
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

struct gfx_t
{
    model::doc_t            &doc;
    cairo_t                 *cr;
    const options_t         &opts;
    std::vector< gstate_t >  stack;
    clip_mode_t              pending_clip = clip_mode_t::none;
    int                      form_depth   = 0;

    gfx_t(model::doc_t &d, cairo_t *c, const options_t &o)
        : doc(d), cr(c), opts(o)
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

    // Apply any pending W/W* clip AFTER painting, then clear the current path
    // (ISO 32000-1 §8.5.4).
    void finish_path()
    {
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
        if (const ast::obj_t *v = model::resolve(doc, *entry, "/LW"))
            cairo_set_line_width(cr, num(*v, 1.0));
        if (const int *v = model::resolve_if< int >(doc, *entry, "/LC"))
            set_line_cap(*v);
        if (const int *v = model::resolve_if< int >(doc, *entry, "/LJ"))
            set_line_join(*v);
        if (const ast::obj_t *v = model::resolve(doc, *entry, "/ML"))
            cairo_set_miter_limit(cr, num(*v, 10.0));
    }

    void set_line_cap(int cap)
    {
        switch (cap) {
        case 1:  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); break;
        case 2:  cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE); break;
        default: cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT); break;
        }
    }

    void set_line_join(int join)
    {
        switch (join) {
        case 1:  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND); break;
        case 2:  cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL); break;
        default: cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER); break;
        }
    }

    void exec_xobject(const ast::dict_t *resources, const ast::name_t &name)
    {
        if (!resources || form_depth >= 16)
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

        const auto *subtype =
            model::resolve_if< ast::name_t >(doc, *sv->dict, "/Subtype");
        if (!subtype || *subtype != "/Form") {
            if (opts.verbose)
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

        cairo_save(cr);
        stack.push_back(gs());
        ++form_depth;

        if (const auto *mat = model::resolve_if< ast::array_t >(doc, *sv->dict, "/Matrix");
            mat && mat->size() == 6) {
            cairo_matrix_t m{
                num((*mat)[0]), num((*mat)[1]),
                num((*mat)[2]), num((*mat)[3]),
                num((*mat)[4]), num((*mat)[5])
            };
            cairo_transform(cr, &m);
        }

        if (const auto *bbox = model::resolve_if< ast::array_t >(doc, *sv->dict, "/BBox");
            bbox && bbox->size() == 4) {
            const double x1 = num((*bbox)[0]), y1 = num((*bbox)[1]);
            const double x2 = num((*bbox)[2]), y2 = num((*bbox)[3]);
            cairo_rectangle(cr, x1, y1, x2 - x1, y2 - y1);
            cairo_clip(cr);
        }

        const auto *form_res =
            model::resolve_if< ast::dict_t >(doc, *sv->dict, "/Resources");
        run(ops, form_res ? form_res : resources);

        --form_depth;
        stack.pop_back();
        cairo_restore(cr);
    }

    void run(const std::vector< content::op_t > &ops,
             const ast::dict_t *resources)
    {
        for (const auto &op : ops) {
            const auto &name = op.op;
            const auto &a    = op.operands;

            // --- Graphics state ---
            if (name == "q") {
                cairo_save(cr);
                stack.push_back(gs());
            } else if (name == "Q") {
                if (stack.size() > 1) {
                    stack.pop_back();
                    cairo_restore(cr);
                }
            } else if (name == "cm" && a.size() >= 6) {
                cairo_matrix_t m{ num(a[0]), num(a[1]), num(a[2]),
                                  num(a[3]), num(a[4]), num(a[5]) };
                cairo_transform(cr, &m);
            } else if (name == "w" && a.size() >= 1) {
                cairo_set_line_width(cr, std::max(0.0, num(a[0])));
            } else if (name == "J" && a.size() >= 1) {
                set_line_cap(int(num(a[0])));
            } else if (name == "j" && a.size() >= 1) {
                set_line_join(int(num(a[0])));
            } else if (name == "M" && a.size() >= 1) {
                cairo_set_miter_limit(cr, std::max(1.0, num(a[0])));
            } else if (name == "d" && a.size() >= 2) {
                if (const auto *arr = ast::get_if< ast::array_t >(a[0])) {
                    std::vector< double > dashes;
                    dashes.reserve(arr->size());
                    for (const auto &e : *arr)
                        dashes.push_back(std::max(0.0, num(e)));
                    cairo_set_dash(cr, dashes.data(), int(dashes.size()),
                                   num(a[1]));
                }
            } else if (name == "gs" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    apply_extgstate(resources, *n);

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
                cairo_move_to(cr, num(a[0]), num(a[1]));
            } else if (name == "l" && a.size() >= 2) {
                cairo_line_to(cr, num(a[0]), num(a[1]));
            } else if (name == "c" && a.size() >= 6) {
                cairo_curve_to(cr, num(a[0]), num(a[1]), num(a[2]), num(a[3]),
                               num(a[4]), num(a[5]));
            } else if (name == "v" && a.size() >= 4) {
                double cx = 0, cy = 0;
                if (cairo_has_current_point(cr))
                    cairo_get_current_point(cr, &cx, &cy);
                cairo_curve_to(cr, cx, cy, num(a[0]), num(a[1]),
                               num(a[2]), num(a[3]));
            } else if (name == "y" && a.size() >= 4) {
                cairo_curve_to(cr, num(a[0]), num(a[1]), num(a[2]), num(a[3]),
                               num(a[2]), num(a[3]));
            } else if (name == "h") {
                cairo_close_path(cr);
            } else if (name == "re" && a.size() >= 4) {
                cairo_rectangle(cr, num(a[0]), num(a[1]), num(a[2]), num(a[3]));

            // --- Clipping ---
            } else if (name == "W") {
                pending_clip = clip_mode_t::nonzero;
            } else if (name == "W*") {
                pending_clip = clip_mode_t::evenodd;

            // --- Path painting ---
            } else if (name == "S") {
                set_stroke();
                cairo_stroke_preserve(cr);
                finish_path();
            } else if (name == "s") {
                cairo_close_path(cr);
                set_stroke();
                cairo_stroke_preserve(cr);
                finish_path();
            } else if (name == "f" || name == "F") {
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                set_fill();
                cairo_fill_preserve(cr);
                finish_path();
            } else if (name == "f*") {
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                set_fill();
                cairo_fill_preserve(cr);
                finish_path();
            } else if (name == "B") {
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                set_fill();
                cairo_fill_preserve(cr);
                set_stroke();
                cairo_stroke_preserve(cr);
                finish_path();
            } else if (name == "B*") {
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                set_fill();
                cairo_fill_preserve(cr);
                set_stroke();
                cairo_stroke_preserve(cr);
                finish_path();
            } else if (name == "b") {
                cairo_close_path(cr);
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
                set_fill();
                cairo_fill_preserve(cr);
                set_stroke();
                cairo_stroke_preserve(cr);
                finish_path();
            } else if (name == "b*") {
                cairo_close_path(cr);
                cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
                set_fill();
                cairo_fill_preserve(cr);
                set_stroke();
                cairo_stroke_preserve(cr);
                finish_path();
            } else if (name == "n") {
                finish_path();

            // --- Form XObjects ---
            } else if (name == "Do" && a.size() >= 1) {
                if (const auto *n = ast::get_if< ast::name_t >(a[0]))
                    exec_xobject(resources, *n);

            // --- Marked content / harmless metadata ops ---
            } else if (name == "BMC" || name == "BDC" || name == "EMC" ||
                       name == "MP" || name == "DP" || name == "BX" ||
                       name == "EX" || name == "ri" || name == "i") {
                // no-op for rasterization
            } else if (opts.verbose) {
                std::fprintf(stderr, "ypdf-render: unimplemented op '%s'\n",
                             name.c_str());
            }
        }
    }
};

} // namespace

surface_t
render_page(model::doc_t &doc, const model::page_t &page, const options_t &opts)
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

    if (const auto bytes = model::contents(doc, page)) {
        std::vector< content::op_t > ops;
        if (content::parse(bytes->data(), bytes->data() + bytes->size(), ops)) {
            gfx_t gfx(doc, cr, opts);
            gfx.run(ops, page.resources);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    return out;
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
