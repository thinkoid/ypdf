// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_PARSER_ERROR_HH
#define YPDF_PARSER_ERROR_HH

#include <ypdf/detail/defs.hh>

#include <cstddef>
#include <iostream>
#include <iterator>

namespace ypdf::parser {

//
// Furthest-failure diagnostic context.  Threaded (by reference, as the last
// parameter) through every parser the way an attribute is, but it is a single
// shared sink rather than a per-call value: leaf parsers write into it on
// failure, keeping the furthest position reached.  The happy path never touches
// it.  Storing a byte offset (not an iterator) keeps the type concrete -- it
// threads uniformly through the iterator-templated parsers -- and recording is
// O(1) for our random-access iterators.  "expected" is a bare literal set at the
// failure site, so it cannot drift out of sync with a table; the human-readable
// message is rendered lazily at report time against the original buffer.
//
struct error_ctx_t {
    std::ptrdiff_t offset   = -1;       // furthest leaf failure (byte offset)
    const char    *expected = nullptr;  // what the leaf at that point wanted
};

//
// Leaf failure recorder.  Records the furthest position seen and returns false,
// so a leaf reads "return fail(first, iter, err, "hex digit");".  Strictly
// further wins; ties are ignored.  No allocation, no formatting on this path.
//
template< typename Iterator >
inline bool fail(Iterator first, Iterator iter, error_ctx_t &err,
                 const char *what)
{
    const auto off = std::distance(first, iter);

    if (off > err.offset) {
        err.offset   = off;
        err.expected = what;
    }

    return false;
}

template< typename Iterator >
void expected(Iterator, Iterator, Iterator, Iterator, const std::string &,
              std::ostream &out = std::cerr);

template< typename Iterator >
inline void expected(Iterator first, Iterator start, Iterator iter, Iterator last,
                     char what, std::ostream &out = std::cerr)
{
    return expected(first, start, iter, last, std::string(1U, what), out);
}

} // ypdf::parser

#include <ypdf/parser/error.cc>

#endif // YPDF_PARSER_ERROR_HH
