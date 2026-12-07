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
//   trailer -- the document trailer: the NEWEST one in the update chain (the
//              same newest-wins policy as xrefs; an xref stream's own dict
//              plays the role for that section).  Empty when none was
//              recovered.
//   cache   -- the fetch() memo: object number -> object, grown lazily on
//              first fetch.  An unordered_map for node stability: references
//              fetch() hands out survive later growth.
//
// load() parses the cross-reference chain over the bytes into a document; a
// document whose chain is broken or missing is recovered by scanning it for
// indirect objects and synthesizing the table from what was found.  fetch()
// is the on-demand deref -- including objects packed in compressed object
// streams (ObjStm), which the scan can't reach.

#include <ypdf/model/crypt.hh>
#include <ypdf/parser.hh>

#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ypdf::model {

namespace ast = ypdf::parser::ast;

// Decoded payload and parsed header table of a compressed object stream
// (ObjStm), memoized per container object number in doc_t so fetching N
// objects from the same container inflates it once rather than N times.
struct objstm_t
{
    std::string decoded;
    int first = 0;
    std::vector< std::pair< int, int > > table;
};

struct doc_t
{
    std::ranges::subrange< const char * > source;
    std::vector< ast::xref_t > xrefs;
    ast::dict_t trailer;
    std::unordered_map< int, ast::iobj_t > cache;
    std::unordered_map< int, objstm_t > objstms;
    std::optional< crypt_t > crypt;
};

// Parse the cross-reference chain over [first, last) into a document, falling
// back to a linear scan for indirect objects when the chain is unusable;
// nullopt when neither yields a table or when an encrypted document fails
// authentication with <password> (empty string by default).
std::optional< doc_t > load(const char *first, const char *last);
std::optional< doc_t > load(const char *first, const char *last,
                            std::string_view password);

// Fetch the object behind a ref or an xref entry, memoized in doc.cache.
// The returned reference points into the memo (stable across later fetches);
// a failed fetch is an empty-bodied object, memoized too.
const ast::iobj_t &fetch(doc_t &, const ast::ref_t &);
const ast::iobj_t &fetch(doc_t &, const ast::xref_t &);

// Follow any chain of indirect references starting at <obj> (with cycle
// detection) and return the concrete value, or nullptr if unresolved, cyclic,
// or empty-bodied.  A direct object is returned as-is.
const ast::obj_t *resolve(doc_t &, const ast::obj_t &);
const ast::obj_t *resolve(doc_t &, const ast::dict_t &, const char *);
const ast::obj_t *resolve(doc_t &, const ast::dict_t &, const ast::name_t &);

template< typename T >
inline const T *resolve_if(doc_t &doc, const ast::obj_t &obj)
{
    if (const ast::obj_t *v = resolve(doc, obj))
        return ast::get_if< T >(*v);
    return nullptr;
}

template< typename T >
inline const T *resolve_if(doc_t &doc, const ast::dict_t &dict, const char *key)
{
    if (const ast::obj_t *v = resolve(doc, dict, key))
        return ast::get_if< T >(*v);
    return nullptr;
}

template< typename T >
inline const T *resolve_if(doc_t &doc, const ast::dict_t &dict,
                           const ast::name_t &key)
{
    return resolve_if< T >(doc, dict, key.c_str());
}

// Borrowed view of a resolved indirect stream object (dictionary + raw bytes).
// Pointers point into doc.cache and stay valid across subsequent fetches.
struct stream_view_t
{
    const ast::dict_t   *dict;
    const ast::stream_t *data;
};

// Resolve an indirect reference (or ref chain) to a dict + stream pair.
std::optional< stream_view_t > resolve_stream(doc_t &, const ast::ref_t &);
std::optional< stream_view_t > resolve_stream(doc_t &, const ast::obj_t &);

} // namespace ypdf::model

#endif // YPDF_MODEL_DOC_HH
