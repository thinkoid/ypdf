// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-info: inspect a PDF's metadata, catalog, and page geometry.
//
//     ypdf-info sample.pdf
//
// Exercises the document model (load, resolve_if), decoded strings
// (ast::decode_string), and the page-tree walker (model::pages,
// model::effective_crop_box).
//

#include <ypdf/model/pages.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>
#include <string>

namespace ast   = ypdf::parser::ast;
namespace io    = boost::iostreams;
namespace model = ypdf::model;

static void print_rect(const char *label, const std::optional< model::rect_t > &r)
{
    if (!r)
        return;

    std::printf("  %s: [%.2f %.2f %.2f %.2f] (%.2f x %.2f pts)\n",
                label, r->x1, r->y1, r->x2, r->y2,
                r->x2 - r->x1, r->y2 - r->y1);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: ypdf-info <file.pdf>\n");
        return 2;
    }

    io::mapped_file_source src(argv[1]);

    auto doc = model::load(src.data(), src.data() + src.size());
    if (!doc) {
        std::fprintf(stderr, "ypdf-info: %s: unable to load PDF\n", argv[1]);
        return 1;
    }

    // Header version (%PDF-M.m), overridden by catalog /Version if present.
    std::tuple< int, int > ver{ 0, 0 };
    const char *it = doc->source.begin();
    ypdf::parser::error_ctx_t err;
    const bool have_ver =
        ypdf::parser::version(doc->source.begin(), it, doc->source.end(), ver, err);

    const auto *catalog = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Root");
    if (catalog) {
        if (const auto *cv = model::resolve_if< ast::name_t >(*doc, *catalog, "/Version"))
            std::printf("Version:   %s\n", cv->c_str() + (cv->starts_with('/') ? 1 : 0));
        else if (have_ver)
            std::printf("Version:   %d.%d\n", std::get< 0 >(ver), std::get< 1 >(ver));
    } else if (have_ver) {
        std::printf("Version:   %d.%d\n", std::get< 0 >(ver), std::get< 1 >(ver));
    }

    std::printf("Encrypted: %s\n", ast::has(doc->trailer, "/Encrypt") ? "yes" : "no");
    std::printf("XRef size: %zu\n", doc->xrefs.size());

    if (const auto *info = model::resolve_if< ast::dict_t >(*doc, doc->trailer, "/Info")) {
        static const char *const keys[] = {
            "/Title", "/Author", "/Subject", "/Keywords",
            "/Creator", "/Producer", "/CreationDate", "/ModDate"
        };

        for (const char *key : keys) {
            if (const auto *s = model::resolve_if< ast::string_t >(*doc, *info, key))
                std::printf("%-10s %s\n", key + 1, ast::decode_string(*s).c_str());
        }
    }

    const auto ps = model::pages(*doc);
    std::printf("Pages:     %zu\n", ps.size());

    for (size_t i = 0; i < ps.size(); ++i) {
        const auto &p = ps[i];
        std::printf("Page %zu (obj %d %d R, rot %d):\n",
                    i + 1, p.ref.num, p.ref.gen, p.rotate);
        print_rect("MediaBox", p.media_box);
        print_rect("CropBox ", model::effective_crop_box(p));
    }

    return 0;
}
