// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RESOLVE_HH
#define YPDF_RESOLVE_HH

// xref-driven object resolution: given a parsed xref catalog and the file
// bytes, fetch the indirect object for a ref -- including objects packed in a
// compressed object stream (ObjStm), which the linear sweep can't reach.

#include <ypdf/parser.hh>
#include <ypdf/parser/trivia.hh>
#include <ypdf/stream/decode.hh>

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>

#include <iterator>
#include <optional>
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

        if (ypdf::parser::iobj(first, it, last, obj, err)) {
            // A dict+stream whose /Length is an indirect ref was marker-scanned
            // by the linear parser; now that we hold the catalog, re-frame it
            // authoritatively (a no-op for well-formed bytes, a correction when
            // the marker landed early).
            if (has_indirect_length(obj))
                if (auto framed = frame_indirect(x))
                    return std::move(*framed);
            return obj;
        }

        // The naive parse failed -- the classic case is an indirect-/Length
        // stream whose binary data contains an "endstream" sequence, which
        // defeats marker scanning entirely.  Resolving /Length recovers it.
        if (auto framed = frame_indirect(x))
            return std::move(*framed);
        return {};
    }

    // True iff the parsed object is a dict+stream pair whose /Length is an
    // indirect ref -- the one case the linear sweep could only marker-scan.
    static bool has_indirect_length(const ast::iobj_t &o)
    {
        if (o.body.size() != 2 || !ast::is< ast::dict_t >(o.body[0]) ||
            !ast::is< ast::stream_t >(o.body[1]))
            return false;
        const auto &d = ast::as< ast::dict_t >(o.body[0]);
        return d.has("/Length") && ast::is< ast::ref_t >(d.at("/Length"));
    }

    // Resolve an indirect /Length to a byte count.  The length object is a
    // plain integer (body of one int); anything else is unusable here.
    std::optional< std::size_t > resolve_length(const ast::ref_t &ref) const
    {
        const ast::iobj_t len = fetch(ref);
        if (len.body.size() == 1 && ast::is< int >(len.body[0])) {
            const int n = ast::as< int >(len.body[0]);
            if (n >= 0)
                return std::size_t(n);
        }
        return {};
    }

    // Parse the object at x.off as a dict followed by a stream, framing the
    // stream with its /Length resolved through the catalog.  Returns nullopt
    // unless it really is a dict + indirect-/Length stream we could resolve --
    // resolve() is the operation that belongs to this layer; the byte-level
    // parser stays length-only and never sees the model.  (Direct-int /Length
    // is already the parser's job, so it is intentionally not handled here.)
    std::optional< ast::iobj_t > frame_indirect(const ast::basic_xref_t &x) const
    {
        const char *it = first;
        std::advance(it, x.off);
        parser::error_ctx_t err;

        int num = 0, gen = 0;
        if (!parser::int_(first, it, last, num, err))
            return {};
        parser::trivia(first, it, last);
        if (!parser::int_(first, it, last, gen, err))
            return {};
        parser::trivia(first, it, last);
        if (!parser::keyword(first, it, last, "obj"))
            return {};
        parser::trivia(first, it, last);

        ast::obj_t d;
        if (!parser::obj(first, it, last, d, err) || !ast::is< ast::dict_t >(d))
            return {};

        const auto &dict = ast::as< ast::dict_t >(d);
        if (!dict.has("/Length") || !ast::is< ast::ref_t >(dict.at("/Length")))
            return {};

        const auto len =
            resolve_length(ast::as< ast::ref_t >(dict.at("/Length")));
        if (!len)
            return {};

        parser::trivia(first, it, last);

        ast::stream_t stream;
        if (!parser::stream_(first, it, last, *len, stream, err))
            return {};

        ast::sequence_t body;
        body.emplace_back(std::move(d));
        body.emplace_back(std::move(stream));
        return ast::iobj_t{ ast::xref_t(x), std::move(body) };
    }

    // Extract object x.pos from the ObjStm whose container is x.stream.
    ast::iobj_t fetch_objstm(const ast::stream_xref_t &x) const
    {
        const auto *cx = find(x.stream);
        if (!cx || !ast::is< ast::basic_xref_t >(*cx))
            return {};

        ast::iobj_t container = fetch_basic(ast::as< ast::basic_xref_t >(*cx));

        const auto &body = container.body;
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

        // One-element body so it renders like any other plain-value object.
        ast::sequence_t body_;
        body_.emplace_back(std::move(val));
        return ast::iobj_t{ ast::xref_t(ast::basic_xref_t{ { table[x.pos].first,
                                                             0 },
                                                           0 }),
                            std::move(body_) };
    }

    // Decode an object stream's raw bytes through its full /Filter chain
    // (FlateDecode + /Predictor in practice, but any supported filter), reusing
    // the shared dispatcher so this path stays in step with the others.  An
    // unknown filter degrades to the raw bytes (best-effort), matching the prior
    // lenient behaviour.
    std::string inflate(const ast::dict_t &dict, const ast::stream_t &raw) const
    {
        namespace io = boost::iostreams;

        ypdf::stream::decode_env env;
        env.resolve = [this](const ast::obj_t &o) -> ast::obj_t {
            if (ast::is< ast::ref_t >(o)) {
                ast::iobj_t io = fetch(ast::as< ast::ref_t >(o));
                if (!io.body.empty())
                    return io.body[0];
                return ast::obj_t(ast::null_t{});
            }
            return o;
        };
        env.stream_bytes = [this](const ast::obj_t &o) -> std::string {
            if (!ast::is< ast::ref_t >(o))
                return {};
            ast::iobj_t io = fetch(ast::as< ast::ref_t >(o));
            if (io.body.size() == 2 && ast::is< ast::stream_t >(io.body[1])) {
                const auto &s = ast::as< ast::stream_t >(io.body[1]);
                return std::string(s.begin(), s.end());
            }
            return {};
        };

        io::filtering_istream in;
        if (!ypdf::stream::push_filters(in, dict, env))
            return std::string(raw.begin(), raw.end()); // best-effort: as-is

        in.push(io::array_source(raw.data(), raw.size()));
        return std::string(std::istreambuf_iterator< char >(in),
                           std::istreambuf_iterator< char >());
    }
};

} // namespace ypdf::resolve

#endif // YPDF_RESOLVE_HH
