// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/error.hh>
#include <ypdf/parser/iobj.hh>
#include <ypdf/parser/obj.hh>
#include <ypdf/parser/trivia.hh>
#include <ypdf/parser/stream.hh>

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
