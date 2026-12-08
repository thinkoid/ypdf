// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_WRITE_FORM_HH
#define YPDF_WRITE_FORM_HH

// AcroForm filling, /AP /N appearance synthesis, /XFA & /Perms stripping,
// and page content-stream stamping / flattening (ISO 32000-1 §12.7).

#include <ypdf/model/acroform.hh>
#include <ypdf/write/writer.hh>

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ypdf::write {

struct fill_options_t
{
    bool strip_xfa = true;     // remove /AcroForm /XFA
    bool strip_perms = true;   // remove /Root /Perms
    bool synthesize_ap = true; // synthesize /AP /N Form XObject streams
    bool flatten = false;      // stamp filled values onto page /Contents & drop widgets
};

// Parsed /DA (default appearance) specification.
struct da_spec_t
{
    ast::name_t font_name = "/Helvetica";
    double      font_size = 0.0; // 0 = auto-size to widget rect
    std::string color_ops = "0 g";
};

da_spec_t parse_da(std::string_view da);

// Map common AcroForm font aliases (/Helv, /Cour, /TiRo, /ZaDb, etc.) to
// standard PDF Base-14 Type 1 font names.
ast::name_t resolve_base14_font(const ast::name_t &alias);

// Build a standard Type 1 Base-14 font dictionary with WinAnsiEncoding.
ast::dict_t make_base14_font_dict(const ast::name_t &base_font);

// Synthesize a text field /AP /N Form XObject (dictionary + content bytes)
// honoring widget /Rect, /DA, /Q alignment (0=L, 1=C, 2=R), /Ff flags
// (multiline = 1<<12, comb = 1<<24), /MaxLen, and optional /AcroForm /DR.
std::pair< ast::dict_t, std::string >
synthesize_text_ap(model::doc_t &doc,
                   const model::rect_t &rect,
                   std::string_view text,
                   std::string_view da,
                   int q = 0,
                   int ff = 0,
                   int max_len = 0,
                   const ast::dict_t *dr = nullptr);

// Button mark style mapped from widget /MK /CA ZapfDingbats captions
// (ISO 32000-1 §12.5.6.19: "4"=check, "l"=disc, "8"=cross, "n"=square).
enum class check_style_t
{
    checkmark,
    circle,
    cross,
    square,
};

check_style_t check_style_from_mk_ca(std::string_view mk_ca);

// Synthesize a checkbox / radio /AP /N Form XObject (vector mark when
// <checked> is true, blank stream when false).
std::pair< ast::dict_t, std::string >
synthesize_check_ap(const model::rect_t &rect, bool checked,
                    check_style_t style = check_style_t::checkmark);

// Fill AcroForm fields keyed by full dotted field name.  Updates /V (and /AS
// for checkboxes/radios), synthesizes /AP /N streams, strips /XFA and /Perms
// per <opts>, and optionally flattens filled widgets onto page /Contents.
// Returns the number of terminal widgets updated.
std::size_t
fill_form(model::doc_t &doc, writer_t &writer,
          const std::unordered_map< std::string, std::string > &values,
          const fill_options_t &opts = {});

// Direct page content-stream stamp (for flattened output or multi-page
// overflow forms such as Form 8949 without AcroForm widget collisions).
struct stamp_t
{
    model::rect_t rect{};
    std::string   text;
    ast::name_t   font_name = "/Helvetica";
    double        font_size = 0.0; // 0 = auto-fit to rect
    int           q = 0;           // 0=left, 1=center, 2=right
    int           ff = 0;          // multiline / comb flags
    int           max_len = 0;
    std::string   color_ops = "0 g";
    bool          is_check = false;
    bool          checked = false;
    check_style_t check_style = check_style_t::checkmark;
};

// Append <stamps> onto <page>'s /Contents stream wrapped in isolated q ... Q
// graphics state, adding Base-14 font resources to the page's /Resources /Font.
bool
stamp_page(model::doc_t &doc, writer_t &writer,
           const model::page_t &page,
           const std::vector< stamp_t > &stamps);

} // namespace ypdf::write

#endif // YPDF_WRITE_FORM_HH
