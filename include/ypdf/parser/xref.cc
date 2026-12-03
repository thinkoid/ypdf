// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/error.hh>
#include <ypdf/parser/xref.hh>
#include <ypdf/parser/lit.hh>
#include <ypdf/parser/numeric.hh>
#include <ypdf/parser/skip.hh>
#include <ypdf/parser/xrefstm.hh>
#include <ypdf/parser/xreftbl.hh>

namespace ypdf::parser {
namespace detail {

template< typename Iterator >
bool xref(Iterator first, Iterator &iter, Iterator last, int num,
          ast::xref_t &attr, error_ctx_t &err)
{
    int off, gen;

    if (!ints(first, iter, last, off, gen, err))
        return false;

    SKIP;

    if (iter == last)
        return fail(first, iter, err, "'f' or 'n' (xref entry)");

    if (*iter == 'f') {
        attr = ast::xref_t(ast::free_xref_t{ num, gen });
        return ++iter, true;
    } else if (*iter == 'n') {
        attr = ast::xref_t(ast::basic_xref_t{ { num, gen }, off });
        return ++iter, true;
    } else
        return fail(first, iter, err, "'f' or 'n' (xref entry)");
}

template< typename Iterator >
bool xrefs(Iterator first, Iterator &iter, Iterator last, int i, int n,
           std::vector< ast::xref_t > &attr, error_ctx_t &err)
{
    std::vector< ast::xref_t > subsection;

    for (n += i; i < n; ++i, SKIP) {
        ast::xref_t xref_;

        if (!xref(first, iter, last, i, xref_, err))
            return false;

        subsection.push_back(std::move(xref_));
    }

    return attr = std::move(subsection), true;
}

template< typename Iterator >
bool xrefs(Iterator first, Iterator &iter, Iterator last,
           std::vector< ast::xref_t > &attr, error_ctx_t &err)
{
    int i, n;

    if (!ints(first, iter, last, i, n, err))
        return false;

    SKIP;

    std::vector< ast::xref_t > subsection;

    if (!xrefs(first, iter, last, i, n, subsection, err))
        return false;

    return attr = std::move(subsection), true;
}

} // namespace detail

template< typename Iterator >
bool rstartxref(Iterator first, Iterator &iter, Iterator last, off_t &attr,
                error_ctx_t &err)
{
    off_t off = 0;

    {
        const char text[] = "ferxtrats";

        auto rbeg = std::reverse_iterator(last);
        auto rend = std::reverse_iterator(first);

        auto riter = std::search(rbeg, rend, text, text + sizeof text - 1);

        if (riter == rend)
            return fail(first, iter, err, "startxref");

        iter = riter.base();
    }

    if (SKIP && int_(first, iter, last, off, err))
        return attr = off, true;

    return false;
}

template< typename Iterator >
bool startxref(Iterator first, Iterator &iter, Iterator last, off_t &attr,
               error_ctx_t &err)
{
    int n = 0;

    if (lit(first, iter, last, "startxref") && SKIP &&
        int_(first, iter, last, n, err)) {
        return attr = n, true;
    }

    return fail(first, iter, err, "startxref");
}

template< typename Iterator >
bool xrefs(Iterator first, Iterator &iter, Iterator last,
           std::vector< ast::xref_t > &attr, error_ctx_t &err)
{
    std::vector< ast::xref_t > section;

    if (!lit(first, iter, last, "xref"))
        return fail(first, iter, err, "'xref'");

    SKIP;

    int c = 0;

    for (; iter != last && std::isdigit((unsigned char)*iter); ++c, SKIP) {
        std::vector< ast::xref_t > subsection;

        if (!detail::xrefs(first, iter, last, subsection, err))
            break;

        section.insert(section.end(), subsection.begin(), subsection.end());
    }

    if (0 == c)
        return fail(first, iter, err, "xref subsection");

    return attr = section, true;
}

template< typename Iterator >
bool xrefs_section(Iterator first, Iterator &iter, Iterator last,
                   std::vector< ast::xref_t > &attr, ast::dict_t &trailer_,
                   error_ctx_t &err)
{
    if (iter == last)
        return fail(first, iter, err, "xref section");

    using namespace parser;

    if (std::isdigit((unsigned char)*iter))
        return xrefstm(first, iter, last, attr, trailer_, err);
    else if ('x' == *iter)
        return xreftbl(first, iter, last, attr, trailer_, err);
    else
        return fail(first, iter, err, "xref section");
}

} // ypdf::parser
