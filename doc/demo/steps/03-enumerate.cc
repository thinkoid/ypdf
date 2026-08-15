// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#include <ypdf/model/doc.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>

namespace ast = ypdf::parser::ast;
namespace io = boost::iostreams;
namespace model = ypdf::model;

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: ypdf-objects <file.pdf>\n");
        return 2;
    }

    io::mapped_file_source src(argv[1]);

    auto doc = model::load(src.data(), src.data() + src.size());

    if (!doc) {
        std::fprintf(stderr, "ypdf-objects: %s: no objects\n", argv[1]);
        return 1;
    }

    for (const auto &xref : doc->xrefs) {
        const auto &iobj = model::fetch(*doc, xref);

        // A free entry, or one the fetch could not resolve, has no body.
        if (iobj.body.empty())
            continue;

        const auto &head = iobj.body.front();
        const auto &ref = iobj.xref.ref();

        std::printf("%5d %d", ref.num, ref.gen);

        // /Type is what a reader recognizes the object by, when it says.
        if (ast::is< ast::dict_t >(head)) {
            const auto &dict = ast::as< ast::dict_t >(head);

            if (ast::has(dict, "/Type")) {
                const auto &type = ast::at(dict, "/Type");
                std::printf(" %s", ast::as< ast::name_t >(type).c_str());
            }
        }

        std::printf("\n");
    }

    return 0;
}
