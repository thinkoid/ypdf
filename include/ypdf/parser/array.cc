// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/array.hh>
#include <ypdf/parser/error.hh>
#include <ypdf/parser/lit.hh>
#include <ypdf/parser/obj.hh>
#include <ypdf/parser/trivia.hh>

namespace ypdf::parser {

template< typename Iterator >
bool array(Iterator first, Iterator &iter, Iterator last, ast::array_t &attr,
           error_ctx_t &err)
{
    ast::array_t arr;

    if (lit(first, iter, last, '[')) {
        trivia(first, iter, last);

        for (; iter != last;) {
            //
            // Closing ']' is the only success path -- otherwise an array that
            // runs off the end (no ']') would be wrongly accepted.
            //
            if (lit(first, iter, last, ']'))
                return attr = std::move(arr), true;

            ast::obj_t elem;

            if (!obj(first, iter, last, elem, err))
                return false;

            arr.emplace_back(std::move(elem));
            trivia(first, iter, last);
        }
    }

    return fail(first, iter, err, "']'");
}

} // ypdf::parser
