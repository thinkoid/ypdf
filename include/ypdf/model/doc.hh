// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_MODEL_DOC_HH
#define YPDF_MODEL_DOC_HH

// doc_t: the whole PDF as the library sees it.
//
//   source  -- the BORROWED input bytes (the caller keeps them alive for the
//              document's lifetime, e.g. a memory-mapped file)
//   xrefs   -- the cross-reference table: one entry per object, ordered by
//              object number, the newest version of each (incremental updates
//              already folded)
//   objects -- the fetch() memo: object number -> object, grown lazily on
//              first fetch.  An unordered_map for node stability: references
//              fetch() hands out survive later growth.
//
// load() parses the cross-reference chain over the bytes into a document;
// fetch() is the on-demand deref -- including objects packed in compressed
// object streams (ObjStm), which the linear sweep can't reach.

#include <ypdf/parser.hh>

#include <optional>
#include <ranges>
#include <unordered_map>
#include <vector>

namespace ypdf::model {

namespace ast = ypdf::parser::ast;

struct doc_t
{
    std::ranges::subrange< const char * > source;
    std::vector< ast::xref_t > xrefs;
    std::unordered_map< int, ast::iobj_t > objects;
};

// Parse the cross-reference chain over [first, last) into a document; nullopt
// when no usable xref was found.
std::optional< doc_t > load(const char *first, const char *last);

// Fetch the object behind a ref or an xref entry, memoized in doc.objects.
// The returned reference points into the memo (stable across later fetches);
// a failed fetch is an empty-bodied object, memoized too.
const ast::iobj_t &fetch(doc_t &, const ast::ref_t &);
const ast::iobj_t &fetch(doc_t &, const ast::xref_t &);

} // namespace ypdf::model

#endif // YPDF_MODEL_DOC_HH
