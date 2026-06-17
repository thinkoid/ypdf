// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/character.hh>
#include <ypdf/parser/lit.hh>
#include <ypdf/parser/iterator_guard.hh>

namespace ypdf::parser {

template< typename Iterator >
bool lit(Iterator, Iterator &iter, Iterator last, const std::string &s)
{
    // Non-destructive on failure: a partial match consumes nothing, so callers
    // do not need to wrap every speculative lit() in an iterator guard.
    Iterator i     = iter;
    auto     other = s.begin();

    for (; i != last && other != s.end() && *i == *other; ++i, ++other)
        ;

    if (other != s.end())
        return false;

    return iter = i, true;
}

// A keyword is a literal that must be followed by a token boundary -- end of
// input, a delimiter, or whitespace -- so that "trueX", "nullify", "endobject"
// are not mistaken for the keyword plus trailing garbage.  Non-destructive on
// failure, like lit().
template< typename Iterator >
bool keyword(Iterator first, Iterator &iter, Iterator last, const std::string &s)
{
    Iterator i = iter;

    if (!lit(first, i, last, s))
        return false;

    if (i != last && is_regular(*i))
        return false;

    return iter = i, true;
}

template< typename Iterator >
bool lit(Iterator, Iterator &iter, Iterator last, char c)
{
    if (iter != last && *iter == c) {
        return ++iter, true;
    }

    return false;
}

} // ypdf::parser
