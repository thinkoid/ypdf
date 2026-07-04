// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/error.hh>
#include <ypdf/parser/xref.hh>

namespace ypdf::parser {

template< typename Iterator >
bool xreftbl(Iterator first, Iterator &iter, Iterator last,
             std::vector< ast::xref_t > &attr, error_ctx_t &err)
{
    std::vector< ast::xref_t > section;
    ast::dict_t                trailer_;

    if (!parser::xrefs(first, iter, last, section, err))
        return false;

    SKIP;

    if (!trailer(first, iter, last, trailer_, err))
        return false;

    {
        iter = last; // default: no more sections

        if (ast::has(trailer_, "/Prev") && ast::is< int >(ast::at(trailer_, "/Prev"))) {
            // Seek in off_t and bounds-check first: a negative or out-of-range
            // /Prev must not move the iterator outside [first, last] (UB).  An
            // out-of-range /Prev simply ends the chain.
            const off_t off = as< int >(ast::at(trailer_, "/Prev"));

            if (0 <= off && off <= std::distance(first, last))
                std::advance((iter = first), off);
        }
    }

    return attr = std::move(section), true;
}

} // ypdf::parser
