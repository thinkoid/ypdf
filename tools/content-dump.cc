// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-content-dump: scan decoded page /Contents streams and report per-page
// operator counts and referenced resource names (/Font, /XObject, /ExtGState,
// /ColorSpace, /Shading).  Pass --ops to print every operator and operand.
//
//   ypdf-content-dump [--ops] <file.pdf>
//

#include <ypdf/content/parse.hh>
#include <ypdf/model/pages.hh>
#include "canonical_dump.hh"

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace ast     = ypdf::parser::ast;
namespace content = ypdf::content;
namespace dump    = ypdf::dump;
namespace io      = boost::iostreams;
namespace model   = ypdf::model;

namespace {

void
print_set(const char *label, const std::set< std::string > &names)
{
    if (names.empty())
        return;

    std::printf(" %s=[", label);
    bool first = true;
    for (const auto &n : names) {
        if (!first)
            std::printf(",");
        std::printf("%s", n.c_str());
        first = false;
    }
    std::printf("]");
}

} // namespace

int main(int argc, char **argv)
{
    bool show_ops = false;
    const char *path = nullptr;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--ops") == 0)
            show_ops = true;
        else if (!path)
            path = argv[i];
        else {
            std::fprintf(stderr, "usage: ypdf-content-dump [--ops] <file.pdf>\n");
            return 2;
        }
    }

    if (!path) {
        std::fprintf(stderr, "usage: ypdf-content-dump [--ops] <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(path);

        auto doc = model::load(src.data(), src.data() + src.size());
        if (!doc)
            return 1;

        const auto ps = model::pages(*doc);
        if (ps.empty())
            return 1;

        for (size_t i = 0; i < ps.size(); ++i) {
            const auto bytes = model::contents(*doc, ps[i]);
            if (!bytes) {
                std::printf("page %zu: contents:err\n", i + 1);
                continue;
            }

            std::vector< content::op_t > ops;
            ypdf::parser::error_ctx_t err;
            if (!content::parse(bytes->data(), bytes->data() + bytes->size(),
                                ops, err)) {
                std::printf("page %zu: parse:err@%td\n", i + 1, err.offset);
                continue;
            }

            std::set< std::string > fonts, xobjs, gstates, cspaces, shadings;
            size_t inline_images = 0;

            for (const auto &op : ops) {
                if (op.op == "Tf" && !op.operands.empty()) {
                    if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                        fonts.insert(*n);
                } else if (op.op == "Do" && !op.operands.empty()) {
                    if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                        xobjs.insert(*n);
                } else if (op.op == "gs" && !op.operands.empty()) {
                    if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                        gstates.insert(*n);
                } else if ((op.op == "CS" || op.op == "cs") && !op.operands.empty()) {
                    if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                        cspaces.insert(*n);
                } else if (op.op == "sh" && !op.operands.empty()) {
                    if (const auto *n = ast::get_if< ast::name_t >(op.operands[0]))
                        shadings.insert(*n);
                } else if (op.op == "BI") {
                    ++inline_images;
                }
            }

            std::printf("page %zu: ops=%zu", i + 1, ops.size());
            print_set("fonts", fonts);
            print_set("xobjects", xobjs);
            print_set("gstates", gstates);
            print_set("cspaces", cspaces);
            print_set("shadings", shadings);
            if (inline_images)
                std::printf(" inline-images=%zu", inline_images);
            std::printf("\n");

            if (show_ops) {
                for (const auto &op : ops) {
                    std::printf("  ");
                    for (const auto &arg : op.operands)
                        std::printf("%s ", dump::render(arg).c_str());
                    std::printf("%s\n", op.op.c_str());
                }
            }
        }

        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "ypdf-content-dump: %s\n", e.what());
        return 2;
    }
}
