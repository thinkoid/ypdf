// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/stream.hh>
#include <ypdf/parser/eol.hh>
#include <ypdf/parser/error.hh>

#include <cstddef>
#include <iterator>

namespace ypdf::parser {

template< typename Iterator >
bool streambuf_(Iterator first, Iterator &iter, Iterator last,
                ast::stream_t &attr, error_ctx_t &err)
{
    ast::stream_t str;

    for (; iter != last; ++iter) {
        {
            YPDF_ITERATOR_GUARD(iter);

            //
            // The EOL before "endstream" is PDF syntax, not stream data, and is
            // optional -- consume it if present, then terminate on "endstream".
            // (A zero-length stream is "stream\nendstream": the only EOL was
            // already eaten by stream_, so requiring one here swallowed
            // "endstream" as data and ran to EOF.)  The linear sweep can't
            // resolve an indirect /Length, so "endstream" is the terminator;
            // /Length-authoritative decoding is the xref path's job.
            //
            eol(first, iter, last);

            if (lit(first, iter, last, "endstream")) {
                attr = std::move(str);
                YPDF_PARSE_SUCCESS;
            }
        }

        str.emplace_back(*iter);
    }

    return fail(first, iter, err, "endstream");
}

template< typename Iterator >
bool stream_(Iterator first, Iterator &iter, Iterator last, ast::stream_t &attr,
             error_ctx_t &err)
{
    {
        // TODO: eval
        YPDF_ITERATOR_GUARD(iter);

        if (!keyword(first, iter, last, "stream"))
            return fail(first, iter, err, "stream keyword");

        YPDF_ITERATOR_RELEASE;
    }

    return eol(first, iter, last) && streambuf_(first, iter, last, attr, err);
}

template< typename Iterator >
bool streambuf_(Iterator first, Iterator &iter, Iterator last, std::size_t len,
                ast::stream_t &attr, error_ctx_t &err)
{
    {
        //
        // /Length is authoritative: take exactly len bytes, then require the
        // "endstream" marker (modulo the optional EOL that is PDF syntax, not
        // data).  If the count doesn't land on "endstream", /Length was wrong
        // -- discard the attempt and fall through to marker scanning, which is
        // recovery only.
        //
        YPDF_ITERATOR_GUARD(iter);

        if (std::size_t(std::distance(iter, last)) >= len) {
            ast::stream_t str;

            for (std::size_t i = 0; i < len; ++i, ++iter)
                str.emplace_back(*iter);

            eol(first, iter, last);

            if (lit(first, iter, last, "endstream")) {
                attr = std::move(str);
                YPDF_PARSE_SUCCESS;
            }
        }
    }

    return streambuf_(first, iter, last, attr, err);
}

template< typename Iterator >
bool stream_(Iterator first, Iterator &iter, Iterator last, std::size_t len,
             ast::stream_t &attr, error_ctx_t &err)
{
    {
        YPDF_ITERATOR_GUARD(iter);

        if (!keyword(first, iter, last, "stream"))
            return fail(first, iter, err, "stream keyword");

        YPDF_ITERATOR_RELEASE;
    }

    return eol(first, iter, last) &&
           streambuf_(first, iter, last, len, attr, err);
}

} // ypdf::parser
