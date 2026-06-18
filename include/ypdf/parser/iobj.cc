// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/error.hh>
#include <ypdf/parser/iobj.hh>
#include <ypdf/parser/lookahead.hh>
#include <ypdf/parser/obj.hh>
#include <ypdf/parser/trivia.hh>
#include <ypdf/parser/stream.hh>

#include <ypdf/parser/ast/dict.hh>

#include <cstddef>
#include <optional>

namespace ypdf::parser {

namespace detail {

// Direct-integer /Length, if present and non-negative -- the only form the
// linear sweep can honour (an indirect ref needs the xref model).
inline std::optional< std::size_t > direct_length(const ast::dict_t &dict)
{
    if (dict.has("/Length") && ast::is< int >(dict.at("/Length"))) {
        const int n = ast::as< int >(dict.at("/Length"));
        if (n >= 0)
            return std::size_t(n);
    }
    return std::nullopt;
}

// Frame a stream against the dictionary that precedes it: direct-int /Length is
// authoritative, otherwise marker scanning is the recovery path.
template< typename Iterator >
inline bool bound_stream(Iterator first, Iterator &iter, Iterator last,
                         const ast::dict_t &dict, ast::stream_t &attr,
                         error_ctx_t &err)
{
    if (const auto len = direct_length(dict))
        return stream_(first, iter, last, *len, attr, err);
    return stream_(first, iter, last, attr, err);
}

// Parse the next body object.  A stream is not self-delimiting, so it binds to
// the dictionary immediately preceding it -- the one place a body object's
// parse depends on its left context.
template< typename Iterator >
inline bool body_object(Iterator first, Iterator &iter, Iterator last,
                        const ast::sequence_t &body, ast::obj_t &attr,
                        error_ctx_t &err)
{
    if (!body.empty() && ast::is< ast::dict_t >(body.back()) &&
        lookahead(iter, last, "stream")) {
        ast::stream_t stream;

        if (!bound_stream(first, iter, last, ast::as< ast::dict_t >(body.back()),
                          stream, err))
            return false;

        attr = std::move(stream);
        return true;
    }

    return obj(first, iter, last, attr, err);
}

} // namespace detail

template< typename Iterator >
bool iobj(Iterator first, Iterator &iter, Iterator last, ast::iobj_t &attr,
          error_ctx_t &err)
{
    Iterator where = iter;

    int num;
    if (int_(first, iter, last, num, err)) {
        trivia(first, iter, last);

        int gen = 0;
        if (int_(first, iter, last, gen, err)) {
            trivia(first, iter, last);

            if (keyword(first, iter, last, "obj")) {
                trivia(first, iter, last);

                ast::sequence_t body;

                for (; iter != last;) {
                    if (keyword(first, iter, last, "endobj")) {
                        attr = ast::iobj_t{ ast::basic_xref_t{
                                                { num, gen },
                                                std::distance(first, where) },
                                            std::move(body) };

                        return true;
                    }

                    ast::obj_t subobj;

                    if (!detail::body_object(first, iter, last, body, subobj,
                                             err))
                        return false;

                    body.emplace_back(std::move(subobj));

                    trivia(first, iter, last);
                }
            }
        }
    }

    return fail(first, iter, err, "indirect object (N G obj ... endobj)");
}

} // ypdf::parser
