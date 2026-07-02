// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_STREAM_DECODE_HH
#define YPDF_STREAM_DECODE_HH

// Central filter dispatcher: fold a stream's /Filter chain (+ /DecodeParms) over
// its raw bytes and return the decoded result.  Generalizes the inline switch in
// xrefstm.cc so any stream -- not just xref streams -- can be decoded by name.
// The chain is pushed onto a boost::iostreams::filtering_istream; see decode.cc
// for the push-order mechanism.

#include <ypdf/parser/ast/obj.hh>
#include <ypdf/parser/ast/dict.hh>
#include <ypdf/parser/ast/stream.hh>

#include <boost/iostreams/filtering_stream.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace ypdf::stream {

namespace ast = ypdf::parser::ast;

// Hooks the caller supplies so the dispatcher can follow indirect references
// without depending on the resolver: resolve() collapses a value to a concrete
// object, stream_bytes() returns the raw bytes of a referenced stream (used for
// /JBIG2Globals).  The defaults make the dispatcher usable on self-contained
// dictionaries (e.g. unit tests).
struct decode_env
{
    std::function< ast::obj_t(const ast::obj_t &) > resolve =
        [](const ast::obj_t &o) { return o; };
    std::function< std::string(const ast::obj_t &) > stream_bytes =
        [](const ast::obj_t &) { return std::string(); };
};

// Push <dict>'s /Filter chain (honouring /DecodeParms) onto the input filter
// stream <s>, in decode order; the caller pushes the byte source afterwards and
// then reads.  Returns false if the chain names an unknown filter.  Shared by
// decode() and by the xref-stream and object-stream decoders, so every site
// stacks the same filters.
bool push_filters(boost::iostreams::filtering_istream &s,
                  const ast::dict_t &dict, const decode_env &env = {});

// Build a filtering_istream over the <size> bytes at <data>: stack <dict>'s
// /Filter chain (via push_filters) and then push the bytes as the source, so the
// result is ready to read.  Returns nullptr if the chain names an unknown
// filter.  The returned stream borrows the bytes, which must outlive it.  This
// is the single point where a decoding input stream is assembled -- decode(),
// the resolver's ObjStm inflate, and the xref-stream reader all go through it.
std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const char *data,
                       std::size_t size, const decode_env &env = {});

// Convenience overload for a parsed stream object.
inline std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const ast::stream_t &stream,
                       const decode_env &env = {})
{
    return make_filtering_istream(dict, stream.data(), stream.size(), env);
}

// Decode <raw> per <dict>'s /Filter chain.  Returns the decoded bytes, raw
// unchanged when there is no filter, or nullopt when the chain names an unknown
// filter or the decode fails (so callers can skip rather than emit garbage).
std::optional< std::string >
decode(const ast::dict_t &dict, const std::string &raw,
       const decode_env &env = {});

} // namespace ypdf::stream

#endif // YPDF_STREAM_DECODE_HH
