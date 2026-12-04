// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RENDER_FONT_HH
#define YPDF_RENDER_FONT_HH

// Font loading, encoding, metrics, and /ToUnicode CMap support for ypdf-render.
//
// Owns a FreeType library and Fontconfig config per session and memoizes loaded
// PDF font objects so multi-page rendering and whole-document text search never
// reload or re-query fonts repeatedly.

#include <ypdf/model/doc.hh>

#include <cairo/cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ypdf::render {

struct decoded_glyph_t
{
    uint32_t    code  = 0;     // PDF character code (1 or 2 bytes)
    uint32_t    gid   = 0;     // FreeType glyph index
    double      width = 500.0; // advance in 1/1000 text-space units
    std::string utf8;          // Unicode text for extraction / search
};

struct font_t
{
    cairo_font_face_t *cairo_face = nullptr;
    FT_Face            ft_face    = nullptr;
    std::vector< unsigned char > bytes; // backing storage for FT_New_Memory_Face

    bool   is_cid        = false;
    bool   cid_identity  = false;
    bool   is_embedded   = false;
    bool   is_type3      = false;
    int    first_char    = 0;
    double default_width = 500.0;

    std::array< double, 6 >       font_matrix{ 0.001, 0, 0, 0.001, 0, 0 };
    const parser::ast::dict_t    *char_procs      = nullptr;
    const parser::ast::dict_t    *type3_resources = nullptr;

    std::vector< double >                         widths;
    std::unordered_map< uint32_t, double >        cid_widths;
    std::unordered_map< uint32_t, std::string >   to_unicode;
    std::array< uint32_t, 256 >                   enc_unicode{};
    std::array< std::string, 256 >                enc_names;
    std::vector< uint16_t >                       cid_to_gid;

    font_t() = default;
    ~font_t();

    font_t(const font_t &) = delete;
    font_t &operator=(const font_t &) = delete;

    // Decode a raw PDF string's byte sequence into positioned glyphs + UTF-8.
    std::vector< decoded_glyph_t > decode(const std::string &raw_bytes) const;
};

struct font_cache_t
{
    FT_Library ft_lib = nullptr;
    std::unordered_map< const parser::ast::dict_t *, std::unique_ptr< font_t > >
        cache;

    font_cache_t();
    ~font_cache_t();

    font_cache_t(const font_cache_t &) = delete;
    font_cache_t &operator=(const font_cache_t &) = delete;

    // Resolve and cache the PDF font dictionary <font_dict>.  Returns nullptr
    // only if no face could be loaded at all.
    const font_t *get(model::doc_t &doc, const parser::ast::dict_t &font_dict);
};

// Parse a /ToUnicode CMap stream into code -> UTF-8 mappings (exposed for tests).
std::unordered_map< uint32_t, std::string >
parse_tounicode_cmap(const std::string &cmap);

} // namespace ypdf::render

#endif // YPDF_RENDER_FONT_HH
