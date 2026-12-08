// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_MODEL_ACROFORM_HH
#define YPDF_MODEL_ACROFORM_HH

// Read-only AcroForm inspection model (ISO 32000-1 §12.7).
//
// Walks /Root -> /AcroForm -> /Fields recursively with cycle guards and
// inheritable attribute propagation (/FT, /Ff, /Q, /DA, /MaxLen, /TU, /TM, /V),
// resolves merged and split field/widget dictionaries, and maps every terminal
// widget to its owning page via /P or page /Annots matching.

#include <ypdf/model/doc.hh>
#include <ypdf/model/pages.hh>

#include <optional>
#include <string>
#include <vector>

namespace ypdf::model {

struct field_t
{
    ast::ref_t                 ref{};          // terminal widget indirect ref
    ast::ref_t                 field_ref{};    // owning field ref (same as ref when merged)
    const ast::dict_t         *dict = nullptr;       // widget dictionary
    const ast::dict_t         *field_dict = nullptr; // owning field dictionary

    std::string                name;           // full dotted /T name (UTF-8)
    std::string                alt_name;       // /TU tooltip (UTF-8)
    std::string                mapping_name;   // /TM export name (UTF-8)
    ast::name_t                ft;             // inherited /FT (/Tx, /Btn, /Ch, /Sig)
    int                        ff = 0;         // inherited /Ff flags
    int                        q = 0;          // inherited /Q quadding (0=L, 1=C, 2=R)
    std::string                da;             // inherited /DA default appearance
    int                        max_len = 0;    // inherited /MaxLen (0 if unset)

    int                        page = -1;      // 0-based page index (-1 if unknown)
    ast::ref_t                 page_ref{};     // owning page indirect ref
    std::optional< rect_t >    rect;           // widget /Rect

    std::string                value;          // inherited /V (UTF-8 string or /Name)
    ast::name_t                as;             // widget /AS appearance state
    std::string                mk_ca;          // widget /MK /CA normal caption
    std::vector< ast::name_t > on_states;      // non-/Off keys in /AP /N subdict
    bool                       has_ap = false; // true when /AP /N is present
};

struct acroform_t
{
    ast::ref_t              ref{};               // /AcroForm indirect ref (if indirect)
    const ast::dict_t      *dict = nullptr;      // /AcroForm dictionary
    bool                    has_xfa = false;     // /AcroForm /XFA present
    bool                    has_perms = false;   // /Root /Perms present
    bool                    need_appearances = false;
    std::string             da;                  // document-level /DA
    int                     q = 0;               // document-level /Q
    const ast::dict_t      *dr = nullptr;        // document-level /DR
    std::vector< field_t >  fields;              // terminal widgets in tree order
};

// Walk /Root /AcroForm /Fields and resolve owning pages.
acroform_t acroform(doc_t &doc);
acroform_t acroform(doc_t &doc, const std::vector< page_t > &page_list);

} // namespace ypdf::model

#endif // YPDF_MODEL_ACROFORM_HH
