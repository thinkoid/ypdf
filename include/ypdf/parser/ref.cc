// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/ref.hh>
#include <ypdf/parser/error.hh>
#include <ypdf/parser/numeric.hh>
#include <ypdf/parser/skip.hh>

namespace ypdf::parser {

template< typename Iterator >
bool ref(Iterator first, Iterator &iter, Iterator last, ast::ref_t &attr,
         error_ctx_t &err)
{
    int a = 0, b = 0;

    if (int_(first, iter, last, a, err) && skipws(first, iter, last) &&
        int_(first, iter, last, b, err) && skipws(first, iter, last) &&
        lit(first, iter, last, 'R')) {
        return attr = { a, b }, true;
    }

    return fail(first, iter, err, "indirect reference (N G R)");
}

} // ypdf::parser
