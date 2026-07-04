// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_SRC_FILTER_CHAIN_HH
#define YPDF_SRC_FILTER_CHAIN_HH

// Internal representation of a stream's resolved /Filter chain, shared by the
// dispatcher implementation (decode.cc) and the stream-dump oracle tool.  Not
// installed and not part of the public API: library clients decode through
// <ypdf/stream/decode.hh> and never see the chain.

#include <ypdf/stream/decode.hh>

#include <ypdf/parser/ast/dict.hh>
#include <ypdf/parser/ast/name.hh>

#include <optional>
#include <string>
#include <vector>

namespace ypdf::stream {

// One filter of a decode chain, fully resolved: no indirect references
// remain.  parms is the filter's /DecodeParms entry (empty when absent or not
// a dictionary); jbig2_globals carries the decoded bytes of a /JBIG2Globals
// stream (JBIG2 only, empty otherwise).
struct link_t
{
    ast::name_t name;
    ast::dict_t parms;
    std::string jbig2_globals;
};

using chain_t = std::vector< link_t >;

// Resolve <dict>'s /Filter chain (honouring /DecodeParms) to concrete values:
// each filter name zipped with its resolved parameters.  Empty chain when
// there is no filter; nullopt when an entry is malformed.  This is the only
// function that resolves -- the rest of the layer consumes the chain as-is.
std::optional< chain_t > filter_chain(const ast::dict_t &dict,
                                      const resolve_fn &resolve = {});

// Push <chain> onto the input filter stream <s>, in decode order; the caller
// pushes the byte source afterwards and then reads.  Returns false if the
// chain names an unknown filter.
bool push_filters(boost::iostreams::filtering_istream &s, const chain_t &chain);

} // namespace ypdf::stream

#endif // YPDF_SRC_FILTER_CHAIN_HH
