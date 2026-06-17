// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/comment.hh>
#include <ypdf/parser/skip.hh>
#include <ypdf/parser/trivia.hh>

namespace ypdf::parser {

template< typename Iterator >
bool trivia(Iterator first, Iterator &iter, Iterator last)
{
    bool any = false;

    for (bool progressed = true; progressed;) {
        progressed = skipws(first, iter, last);

        if (comment(first, iter, last))
            progressed = true;

        any = any || progressed;
    }

    return any;
}

} // ypdf::parser
