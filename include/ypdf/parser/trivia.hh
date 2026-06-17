// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_TRIVIA_HH
#define YPDF_PARSER_TRIVIA_HH

#include <ypdf/detail/defs.hh>

namespace ypdf::parser {

// PDF "trivia": any run of whitespace and comments, in any order.  A comment
// (% ... EOL) is whitespace as far as the grammar is concerned, so anywhere
// whitespace is legal a comment must be too.  Returns whether anything was
// consumed; never fails.
template< typename Iterator > bool trivia(Iterator, Iterator &, Iterator);

} // ypdf::parser

#include <ypdf/parser/trivia.cc>

#endif // YPDF_PARSER_TRIVIA_HH
