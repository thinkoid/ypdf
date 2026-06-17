// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RESOLVE_HH
#define YPDF_RESOLVE_HH

// xref-driven object resolution: given a parsed xref catalog and the file
// bytes, fetch the indirect object for a ref -- including objects packed in a
// compressed object stream (ObjStm), which the linear sweep can't reach.

#include <ypdf/parser.hh>

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>

#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace ypdf::resolve {

namespace ast = ypdf::parser::ast;

struct resolver_t
{
    const char *                       first, *last;
    const std::vector< ast::xref_t > & catalog;

    // First match wins -> with sections appended startxref-first, that's the
    // newest version of the object (correct incremental-update semantics).
    const ast::xref_t *find(const ast::ref_t &ref) const
    {
        for (const auto &x : catalog)
            if (x.ref().num == ref.num)
                return &x;
        return nullptr;
    }

    ast::iobj_t fetch(const ast::ref_t &ref) const
    {
        if (const auto *x = find(ref))
            return fetch(*x);
        return {};
    }

    ast::iobj_t fetch(const ast::xref_t &x) const
    {
        if (ast::is< ast::basic_xref_t >(x))
            return fetch_basic(ast::as< ast::basic_xref_t >(x));
        if (ast::is< ast::stream_xref_t >(x))
            return fetch_objstm(ast::as< ast::stream_xref_t >(x));
        return {}; // free entry
    }

    ast::iobj_t fetch_basic(const ast::basic_xref_t &x) const
    {
        const char *it = first;
        std::advance(it, x.off);

        ast::iobj_t           obj;
        parser::error_ctx_t   err;
        if (ypdf::parser::iobj(first, it, last, obj, err))
            return obj;
        return {};
    }

    // Extract object x.pos from the ObjStm whose container is x.stream.
    ast::iobj_t fetch_objstm(const ast::stream_xref_t &x) const
    {
        const auto *cx = find(x.stream);
        if (!cx || !ast::is< ast::basic_xref_t >(*cx))
            return {};

        ast::iobj_t container = fetch_basic(ast::as< ast::basic_xref_t >(*cx));
        if (!ast::is< ast::array_t >(container.obj))
            return {};

        const auto &body = ast::as< ast::array_t >(container.obj);
        if (body.size() < 2 || !ast::is< ast::dict_t >(body[0]) ||
            !ast::is< ast::stream_t >(body[1]))
            return {};

        const auto &dict = ast::as< ast::dict_t >(body[0]);
        const auto &raw  = ast::as< ast::stream_t >(body[1]);

        if (!dict.has("/N") || !dict.has("/First") ||
            !ast::is< int >(dict.at("/N")) || !ast::is< int >(dict.at("/First")))
            return {};

        const int N     = ast::as< int >(dict.at("/N"));
        const int first_off = ast::as< int >(dict.at("/First"));

        const std::string decoded = inflate(dict, raw);

        // header: N pairs of "objnum offset" (offsets relative to /First)
        auto df = decoded.cbegin(), it = df, de = decoded.cend();
        parser::error_ctx_t err;
        std::vector< std::pair< int, int > > table;
        for (int k = 0; k < N; ++k) {
            int onum, ooff;
            ypdf::parser::skipws(df, it, de);
            if (!ypdf::parser::int_(df, it, de, onum, err))
                break;
            ypdf::parser::skipws(df, it, de);
            if (!ypdf::parser::int_(df, it, de, ooff, err))
                break;
            table.emplace_back(onum, ooff);
        }

        if (x.pos >= table.size())
            return {};

        auto ob = decoded.cbegin();
        std::advance(ob, (std::ptrdiff_t)first_off + table[x.pos].second);

        ast::obj_t val;
        if (!ypdf::parser::obj(decoded.cbegin(), ob, de, val, err))
            return {};

        // Wrap as a one-element body so it renders like any other object.
        ast::array_t wrap;
        wrap.emplace_back(std::move(val));
        return ast::iobj_t{ ast::xref_t(ast::basic_xref_t{ { table[x.pos].first,
                                                             0 },
                                                           0 }),
                            ast::obj_t(std::move(wrap)) };
    }

    static bool has_flate(const ast::dict_t &dict)
    {
        if (!dict.has("/Filter"))
            return false;
        const auto &f = dict.at("/Filter");
        if (ast::is< ast::name_t >(f))
            return ast::as< ast::name_t >(f) == "/FlateDecode";
        if (ast::is< ast::array_t >(f))
            for (const auto &e : ast::as< ast::array_t >(f))
                if (ast::is< ast::name_t >(e) &&
                    ast::as< ast::name_t >(e) == "/FlateDecode")
                    return true;
        return false;
    }

    static std::string inflate(const ast::dict_t &dict, const ast::stream_t &raw)
    {
        namespace io = boost::iostreams;
        if (!has_flate(dict))
            return std::string(raw.begin(), raw.end()); // best-effort: unfiltered

        io::filtering_istream in;
        in.push(io::zlib_decompressor());
        in.push(io::array_source(raw.data(), raw.size()));
        return std::string(std::istreambuf_iterator< char >(in),
                           std::istreambuf_iterator< char >());
    }
};

} // namespace ypdf::resolve

#endif // YPDF_RESOLVE_HH
