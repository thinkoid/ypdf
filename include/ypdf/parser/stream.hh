// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_STREAM_HH
#define YPDF_PARSER_STREAM_HH

#include <ypdf/detail/defs.hh>
#include <ypdf/parser/ast/stream.hh>
#include <ypdf/parser/error.hh>

#include <cstddef>

namespace ypdf::parser {

template< typename Iterator >
bool streambuf_(Iterator, Iterator &, Iterator, ast::stream_t &, error_ctx_t &);

template< typename Iterator >
bool stream_(Iterator, Iterator &, Iterator, ast::stream_t &, error_ctx_t &);

// /Length-authoritative variants: frame exactly len bytes of stream data, with
// marker scanning as recovery if the count doesn't land on "endstream".
template< typename Iterator >
bool streambuf_(Iterator, Iterator &, Iterator, std::size_t, ast::stream_t &,
                error_ctx_t &);

template< typename Iterator >
bool stream_(Iterator, Iterator &, Iterator, std::size_t, ast::stream_t &,
             error_ctx_t &);

} // ypdf::parser

#include <ypdf/parser/stream.cc>

#endif // YPDF_PARSER_STREAM_HH
