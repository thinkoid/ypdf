// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-streams: list or decode indirect streams in a PDF.
//
//     ypdf-streams sample.pdf          # list streams, filters, and sizes
//     ypdf-streams sample.pdf 11       # write decoded bytes of object 11 to stdout
//
// Exercises model::resolve_stream and the central filter dispatcher
// ypdf::stream::decode() with an indirect-reference resolver hook.
//

#include <ypdf/model/doc.hh>
#include <ypdf/stream/decode.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace ast   = ypdf::parser::ast;
namespace io    = boost::iostreams;
namespace model = ypdf::model;

static std::string describe_filters(model::doc_t &doc, const ast::dict_t &dict)
{
    const ast::obj_t *f = model::resolve(doc, dict, "/Filter");
    if (!f)
        f = model::resolve(doc, dict, "/F");
    if (!f)
        return "(none)";

    if (const auto *n = ast::get_if< ast::name_t >(*f))
        return *n;

    if (const auto *arr = ast::get_if< ast::array_t >(*f)) {
        std::string out;
        for (const auto &elem : *arr) {
            if (const auto *n = model::resolve_if< ast::name_t >(doc, elem)) {
                if (!out.empty())
                    out += " -> ";
                out += *n;
            }
        }
        return out.empty() ? "(none)" : out;
    }

    return "(invalid)";
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3) {
        std::fprintf(stderr, "usage: ypdf-streams <file.pdf> [objnum]\n");
        return 2;
    }

    io::mapped_file_source src(argv[1]);

    auto doc = model::load(src.data(), src.data() + src.size());
    if (!doc) {
        std::fprintf(stderr, "ypdf-streams: %s: unable to load PDF\n", argv[1]);
        return 1;
    }

    const auto resolver = [&doc](const ast::ref_t &r) {
        return &model::fetch(*doc, r);
    };

    // Single-object extraction mode: dump decoded bytes verbatim to stdout.
    if (argc == 3) {
        const int target = std::atoi(argv[2]);

        for (const auto &x : doc->xrefs) {
            if (ast::is< ast::free_xref_t >(x) || x.ref().num != target)
                continue;

            const auto sv = model::resolve_stream(*doc, x.ref());
            if (!sv) {
                std::fprintf(stderr, "ypdf-streams: object %d is not a stream\n",
                             target);
                return 1;
            }

            std::string raw(sv->data->begin(), sv->data->end());
            const auto out = ypdf::stream::decode(*sv->dict, raw, resolver);
            if (!out) {
                std::fprintf(stderr, "ypdf-streams: decode failed for object %d\n",
                             target);
                return 1;
            }

            if (!out->empty())
                std::fwrite(out->data(), 1, out->size(), stdout);
            return 0;
        }

        std::fprintf(stderr, "ypdf-streams: object %d not found\n", target);
        return 1;
    }

    // Listing mode: show every indirect stream, its filter chain, and sizes.
    size_t count = 0;

    for (const auto &x : doc->xrefs) {
        if (ast::is< ast::free_xref_t >(x))
            continue;

        const auto sv = model::resolve_stream(*doc, x.ref());
        if (!sv)
            continue;

        std::string raw(sv->data->begin(), sv->data->end());
        const auto decoded = ypdf::stream::decode(*sv->dict, raw, resolver);
        const std::string filters = describe_filters(*doc, *sv->dict);

        if (decoded) {
            std::printf("%5d %d  %8zu -> %-8zu  %s\n",
                        x.ref().num, x.ref().gen,
                        raw.size(), decoded->size(), filters.c_str());
        } else {
            std::printf("%5d %d  %8zu -> %-8s  %s\n",
                        x.ref().num, x.ref().gen,
                        raw.size(), "err", filters.c_str());
        }

        ++count;
    }

    std::printf("%zu streams\n", count);
    return 0;
}
