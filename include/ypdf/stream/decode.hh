// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_STREAM_DECODE_HH
#define YPDF_STREAM_DECODE_HH

// Central filter dispatcher: fold a stream's /Filter chain (+ /DecodeParms) over
// its raw bytes and return the decoded result.  Generalizes the inline switch in
// xrefstm.cc so any stream -- not just xref streams -- can be decoded by name.
// The chain is pushed onto a boost::iostreams::filtering_istream; see decode.cc
// for the push-order mechanism.
//
// Indirect references are resolved once, up front: the chain builder (internal,
// see src/filter_chain.hh) collapses /Filter, /DecodeParms and every parameter
// value inside to concrete objects through the caller's resolve_fn, so
// everything below it -- the pushers, the stream assembly -- is pure
// byte-plumbing with no callbacks.

#include <ypdf/parser/ast/dict.hh>
#include <ypdf/parser/ast/iobj.hh>
#include <ypdf/parser/ast/ref.hh>
#include <ypdf/parser/ast/stream.hh>

#include <boost/iostreams/filtering_stream.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace ypdf::stream {

namespace ast = ypdf::parser::ast;

// The one capability the chain builder needs from the caller: dereference an
// indirect reference, null when it cannot be resolved.  The default (empty)
// function suits self-contained dictionaries (unit tests, xref streams --
// whose entries the spec requires to be direct).
using resolve_fn = std::function< const ast::iobj_t *(const ast::ref_t &) >;

// Build a filtering_istream over the <size> bytes at <data>: stack <dict>'s
// resolved /Filter chain and then push the bytes as the source, so the result
// is ready to read.  Returns nullptr if the chain is malformed or names an
// unknown filter.  The returned stream borrows the bytes, which must outlive
// it.  This is the single point where a decoding input stream is assembled --
// decode(), the document's ObjStm inflate, and the xref-stream reader all go
// through it.
std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const char *data,
                       std::size_t size, const resolve_fn &resolve = {});

// Convenience overload for a parsed stream object.
inline std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const ast::stream_t &stream,
                       const resolve_fn &resolve = {})
{
    return make_filtering_istream(dict, stream.data(), stream.size(), resolve);
}

// Decode <raw> per <dict>'s /Filter chain.  Returns the decoded bytes, raw
// unchanged when there is no filter, or nullopt when the chain names an unknown
// filter or the decode fails (so callers can skip rather than emit garbage).
std::optional< std::string >
decode(const ast::dict_t &dict, const std::string &raw,
       const resolve_fn &resolve = {});

} // namespace ypdf::stream

#endif // YPDF_STREAM_DECODE_HH
