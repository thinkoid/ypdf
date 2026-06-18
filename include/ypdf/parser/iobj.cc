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

namespace ypdf::parser {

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

                    //
                    // Bind a stream to the dictionary that precedes it.  The
                    // stream is the one PDF object that is not self-delimiting,
                    // so iobj -- which holds the dict in body.back() -- frames
                    // it by passing the dict's /Length down as an inherited
                    // attribute.  A direct-int /Length is authoritative; an
                    // indirect ref can't be resolved here (that needs the xref
                    // model, so it belongs to the resolved layer) and an absent
                    // one leaves nothing to honour -- both fall back to marker
                    // scanning, which is recovery.
                    //
                    if (!body.empty() && ast::is< ast::dict_t >(body.back()) &&
                        lookahead(iter, last, "stream")) {
                        const auto &dict = ast::as< ast::dict_t >(body.back());

                        ast::stream_t stream;

                        const bool ok =
                            dict.has("/Length") &&
                                    ast::is< int >(dict.at("/Length")) &&
                                    ast::as< int >(dict.at("/Length")) >= 0
                                ? stream_(first, iter, last,
                                          std::size_t(ast::as< int >(
                                              dict.at("/Length"))),
                                          stream, err)
                                : stream_(first, iter, last, stream, err);

                        if (!ok)
                            return false;

                        body.emplace_back(std::move(stream));

                        trivia(first, iter, last);

                        continue;
                    }

                    ast::obj_t subobj;

                    if (!obj(first, iter, last, subobj, err))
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
