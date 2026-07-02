// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RESOLVE_HH
#define YPDF_RESOLVE_HH

// xref-driven object resolution: given a parsed xref catalog and the file
// bytes, fetch the indirect object for a ref -- including objects packed in a
// compressed object stream (ObjStm), which the linear sweep can't reach.

#include <ypdf/parser.hh>

#include <optional>
#include <string>
#include <vector>

namespace ypdf::resolve {

namespace ast = ypdf::parser::ast;

struct resolver_t
{
    const char *                       first, *last;
    const std::vector< ast::xref_t > & catalog;

    // Locate the xref entry for a ref (first match wins -> newest version).
    const ast::xref_t *find(const ast::ref_t &ref) const;

    // Fetch the indirect object behind a ref or a specific xref entry.
    ast::iobj_t fetch(const ast::ref_t &ref) const;
    ast::iobj_t fetch(const ast::xref_t &x) const;

    // Fetch an object at a plain (offset) xref entry.
    ast::iobj_t fetch_basic(const ast::basic_xref_t &x) const;

    // True iff the object is a dict+stream pair whose /Length is indirect.
    static bool has_indirect_length(const ast::iobj_t &o);

    // Resolve an indirect /Length to a byte count.
    std::optional< std::size_t > resolve_length(const ast::ref_t &ref) const;

    // Re-frame a dict + indirect-/Length stream authoritatively.
    std::optional< ast::iobj_t > frame_indirect(const ast::basic_xref_t &x) const;

    // Extract an object packed in a compressed object stream (ObjStm).
    ast::iobj_t fetch_objstm(const ast::stream_xref_t &x) const;

    // Decode an object stream's raw bytes through its full /Filter chain.
    std::string inflate(const ast::dict_t &dict, const ast::stream_t &raw) const;
};

} // namespace ypdf::resolve

#endif // YPDF_RESOLVE_HH
