// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RENDER_RENDER_HH
#define YPDF_RENDER_RENDER_HH

// Headless Cairo page renderer layered strictly above libypdf.
//
// Produces an ARGB32 (Cairo native premultiplied) pixel buffer that can be
// written to PNG (ypdf-render) or blitted directly into an SDL2 texture
// (ypdf-view).

#include <ypdf/model/pages.hh>

#include <cstdint>
#include <vector>

namespace ypdf::render {

struct surface_t
{
    int width  = 0;
    int height = 0;
    int stride = 0; // bytes per row (width * 4)
    std::vector< uint32_t > pixels;

    bool empty() const { return width <= 0 || height <= 0 || pixels.empty(); }
};

struct options_t
{
    double dpi          = 150.0; // PDF user space is 72 pt/in
    int    extra_rotate = 0;     // viewer-side rotation (multiple of 90)
    bool   verbose      = false; // log unimplemented operators to stderr
};

// Render <page> from <doc> into an ARGB32 surface.  Returns an empty surface
// if the page has no usable box or fails to decode.
surface_t render_page(model::doc_t &doc, const model::page_t &page,
                      const options_t &opts = {});

// Write a rendered ARGB32 surface to a PNG file.
bool write_png(const surface_t &surf, const char *path);

} // namespace ypdf::render

#endif // YPDF_RENDER_RENDER_HH
