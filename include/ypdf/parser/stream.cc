// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/stream.hh>
#include <ypdf/parser/eol.hh>
#include <ypdf/parser/error.hh>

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

} // ypdf::parser
