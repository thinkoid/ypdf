// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-imgcmp: compare two rendered PNG pages via 8x8-block luminance SSIM
// and RGB mean absolute error (for the Layer 5 visual oracle).
//
//     ypdf-imgcmp <ref.png> <cand.png>
//
// Prints one machine-parseable line:
//     ssim=0.9984 mae=0.0012 dims=612x396:612x396
//

#include <cairo/cairo.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

struct img_t
{
    int width  = 0;
    int height = 0;
    std::vector< uint32_t > argb;
};

bool
load_png(const char *path, img_t &out)
{
    cairo_surface_t *src = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(src);
        return false;
    }

    const int w = cairo_image_surface_get_width(src);
    const int h = cairo_image_surface_get_height(src);
    if (w <= 0 || h <= 0) {
        cairo_surface_destroy(src);
        return false;
    }

    out.width  = w;
    out.height = h;
    out.argb.assign(size_t(w) * size_t(h), 0xffffffffu);

    // Composite over opaque white so RGB24 and ARGB32 PNGs compare uniformly.
    cairo_surface_t *dst = cairo_image_surface_create_for_data(
        reinterpret_cast< unsigned char * >(out.argb.data()),
        CAIRO_FORMAT_ARGB32, w, h, w * 4);
    cairo_t *cr = cairo_create(dst);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);
    cairo_set_source_surface(cr, src, 0.0, 0.0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(dst);
    cairo_surface_destroy(dst);
    cairo_surface_destroy(src);

    return true;
}

inline double
luma(uint32_t px)
{
    const double r = double((px >> 16) & 0xffu);
    const double g = double((px >> 8) & 0xffu);
    const double b = double(px & 0xffu);
    return 0.299 * r + 0.587 * g + 0.114 * b;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 3) {
        std::fprintf(stderr, "usage: ypdf-imgcmp <ref.png> <cand.png>\n");
        return 2;
    }

    img_t a, b;
    if (!load_png(argv[1], a) || !load_png(argv[2], b)) {
        std::fprintf(stderr, "ypdf-imgcmp: failed to load PNG input\n");
        return 2;
    }

    if (std::abs(a.width - b.width) > 2 || std::abs(a.height - b.height) > 2) {
        std::printf("ssim=0.0000 mae=1.0000 dims=%dx%d:%dx%d\n",
                    a.width, a.height, b.width, b.height);
        return 1;
    }

    const int w = std::min(a.width, b.width);
    const int h = std::min(a.height, b.height);

    // Mean absolute error across R, G, B in [0, 1].
    double abs_sum = 0.0;
    for (int y = 0; y < h; ++y) {
        const uint32_t *ra = a.argb.data() + size_t(y) * size_t(a.width);
        const uint32_t *rb = b.argb.data() + size_t(y) * size_t(b.width);
        for (int x = 0; x < w; ++x) {
            const int dr = int((ra[x] >> 16) & 0xffu) - int((rb[x] >> 16) & 0xffu);
            const int dg = int((ra[x] >> 8) & 0xffu) - int((rb[x] >> 8) & 0xffu);
            const int db = int(ra[x] & 0xffu) - int(rb[x] & 0xffu);
            abs_sum += double(std::abs(dr) + std::abs(dg) + std::abs(db));
        }
    }
    const double mae = abs_sum / (double(w) * double(h) * 3.0 * 255.0);

    // 8x8 tiled block mean SSIM (Wang et al. 2004, C1=(0.01*255)^2, C2=(0.03*255)^2).
    constexpr double C1 = 6.5025;
    constexpr double C2 = 58.5225;
    constexpr int    B  = 8;

    double ssim_sum = 0.0;
    size_t blocks   = 0;

    for (int by = 0; by < h; by += B) {
        const int yend = std::min(by + B, h);
        for (int bx = 0; bx < w; bx += B) {
            const int xend = std::min(bx + B, w);
            const double n = double((yend - by) * (xend - bx));

            double sx = 0.0, sy = 0.0;
            for (int y = by; y < yend; ++y) {
                const uint32_t *ra = a.argb.data() + size_t(y) * size_t(a.width);
                const uint32_t *rb = b.argb.data() + size_t(y) * size_t(b.width);
                for (int x = bx; x < xend; ++x) {
                    sx += luma(ra[x]);
                    sy += luma(rb[x]);
                }
            }
            const double mx = sx / n;
            const double my = sy / n;

            double vx = 0.0, vy = 0.0, vxy = 0.0;
            for (int y = by; y < yend; ++y) {
                const uint32_t *ra = a.argb.data() + size_t(y) * size_t(a.width);
                const uint32_t *rb = b.argb.data() + size_t(y) * size_t(b.width);
                for (int x = bx; x < xend; ++x) {
                    const double dx = luma(ra[x]) - mx;
                    const double dy = luma(rb[x]) - my;
                    vx  += dx * dx;
                    vy  += dy * dy;
                    vxy += dx * dy;
                }
            }
            vx  /= n;
            vy  /= n;
            vxy /= n;

            const double num = (2.0 * mx * my + C1) * (2.0 * vxy + C2);
            const double den = (mx * mx + my * my + C1) * (vx + vy + C2);
            ssim_sum += num / den;
            ++blocks;
        }
    }

    const double ssim = blocks ? (ssim_sum / double(blocks)) : 1.0;

    std::printf("ssim=%.4f mae=%.4f dims=%dx%d:%dx%d\n",
                ssim, mae, a.width, a.height, b.width, b.height);
    return 0;
}
