// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-pages: walk a PDF's page tree and audit each page's content stream
// against its declared /Resources dictionary.
//
//     ypdf-pages sample.pdf
//
// Exercises model::pages, model::contents, and content::parse together.
//

#include <ypdf/content/parse.hh>
#include <ypdf/model/pages.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace ast     = ypdf::parser::ast;
namespace content = ypdf::content;
namespace io      = boost::iostreams;
namespace model   = ypdf::model;

static std::set< std::string >
declared_keys(model::doc_t &doc, const ast::dict_t *res, const char *category)
{
    std::set< std::string > names;
    if (!res)
        return names;

    if (const auto *sub = model::resolve_if< ast::dict_t >(doc, *res, category))
        for (const auto &[k, v] : *sub)
            names.insert(k);

    return names;
}

static void print_names(const char *label, const std::set< std::string > &s)
{
    if (s.empty())
        return;

    std::printf("  %-14s", label);
    bool first = true;
    for (const auto &n : s) {
        std::printf("%s%s", first ? "" : ", ", n.c_str());
        first = false;
    }
    std::printf("\n");
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: ypdf-pages <file.pdf>\n");
        return 2;
    }

    io::mapped_file_source src(argv[1]);

    auto doc = model::load(src.data(), src.data() + src.size());
    if (!doc) {
        std::fprintf(stderr, "ypdf-pages: %s: unable to load PDF\n", argv[1]);
        return 1;
    }

    const auto ps = model::pages(*doc);
    if (ps.empty()) {
        std::fprintf(stderr, "ypdf-pages: %s: no pages found\n", argv[1]);
        return 1;
    }

    for (size_t i = 0; i < ps.size(); ++i) {
        const auto &p = ps[i];
        const auto crop = model::effective_crop_box(p);

        std::printf("page %zu (obj %d %d R", i + 1, p.ref.num, p.ref.gen);
        if (crop)
            std::printf(", %.0fx%.0f", crop->x2 - crop->x1, crop->y2 - crop->y1);
        if (p.rotate)
            std::printf(", rot %d", p.rotate);
        std::printf(")\n");

        const auto decl_fonts = declared_keys(*doc, p.resources, "/Font");
        const auto decl_xobjs = declared_keys(*doc, p.resources, "/XObject");

        const auto bytes = model::contents(*doc, p);
        if (!bytes) {
            std::printf("  contents: decode error\n");
            continue;
        }

        std::vector< content::op_t > ops;
        ypdf::parser::error_ctx_t err;
        if (!content::parse(bytes->data(), bytes->data() + bytes->size(), ops, err)) {
            std::printf("  contents: parse error at offset %td (%s)\n",
                        err.offset, err.expected ? err.expected : "unknown");
            continue;
        }

        std::set< std::string > used_fonts, used_xobjs;
        size_t inline_images = 0;

        for (const auto &op : ops) {
            if (op.op == "Tf" && !op.operands.empty()) {
                if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                    used_fonts.insert(*n);
            } else if (op.op == "Do" && !op.operands.empty()) {
                if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                    used_xobjs.insert(*n);
            } else if (op.op == "BI") {
                ++inline_images;
            }
        }

        std::printf("  contents:     %zu bytes, %zu ops", bytes->size(), ops.size());
        if (inline_images)
            std::printf(", %zu inline image(s)", inline_images);
        std::printf("\n");

        print_names("fonts decl:", decl_fonts);
        print_names("fonts used:", used_fonts);
        print_names("xobjs decl:", decl_xobjs);
        print_names("xobjs used:", used_xobjs);
    }

    return 0;
}
