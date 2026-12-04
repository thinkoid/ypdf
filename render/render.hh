// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RENDER_RENDER_HH
#define YPDF_RENDER_RENDER_HH

// Headless Cairo + FreeType page renderer and text/search engine layered
// strictly above libypdf.
//
// Produces an ARGB32 (Cairo native premultiplied) pixel buffer that can be
// written to PNG (ypdf-render) or blitted directly into an SDL2 texture
// (ypdf-view), and shares the exact same content/font walker for fast
// off-screen text extraction and vim-style document search.

#include "font.hh"

#include <ypdf/model/pages.hh>

#include <cstdint>
#include <string>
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

struct highlight_t
{
    model::rect_t rect{};        // PDF user-space box
    bool          active = false; // true for the currently focused match
};

struct text_glyph_t
{
    size_t        byte_start = 0;
    size_t        byte_len   = 0;
    model::rect_t rect{}; // PDF user-space bounding box
};

struct page_text_t
{
    std::string                 text;
    std::vector< text_glyph_t > glyphs;
};

struct search_hit_t
{
    int                          page_idx = 0;
    std::vector< model::rect_t > rects; // merged per-line PDF user-space boxes
};

struct outline_item_t
{
    std::string title;
    int         page_idx = -1; // 0-based target page, or -1 if unresolved
    int         depth    = 0;  // nesting level (0 = top-level)
};

struct link_t
{
    model::rect_t rect{};       // PDF user-space bounding box
    int           page_idx = 0; // 0-based target page
};

// Render <page> from <doc> into an ARGB32 surface.  Pass a session-scoped
// <fonts> cache to avoid reloading fonts across page turns, and optional
// <highlights> to overlay translucent search match boxes in PDF user space.
surface_t render_page(model::doc_t &doc, const model::page_t &page,
                      const options_t &opts = {},
                      font_cache_t *fonts = nullptr,
                      const std::vector< highlight_t > *highlights = nullptr);

// Extract searchable UTF-8 text and per-glyph PDF user-space bounding boxes
// from <page> without allocating or rasterizing a Cairo surface.
page_text_t extract_page_text(model::doc_t &doc, const model::page_t &page,
                              font_cache_t &fonts);

// Case-insensitive substring search across all <pages>, returning merged
// per-line highlight boxes for every occurrence in document order.
std::vector< search_hit_t >
search_document(model::doc_t &doc, const std::vector< model::page_t > &pages,
                font_cache_t &fonts, const std::string &query);

// Extract flattened document outline (/Root -> /Outlines) with resolved
// 0-based target page indices.
std::vector< outline_item_t >
extract_outline(model::doc_t &doc, const std::vector< model::page_t > &pages);

// Extract clickable internal page links (/Annots with /Subtype /Link) on <page>.
std::vector< link_t >
extract_page_links(model::doc_t &doc, const model::page_t &page,
                   const std::vector< model::page_t > &pages);

// Write a rendered ARGB32 surface to a PNG file.
bool write_png(const surface_t &surf, const char *path);

} // namespace ypdf::render

#endif // YPDF_RENDER_RENDER_HH
