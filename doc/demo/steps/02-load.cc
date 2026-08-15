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

    std::printf("%zu xrefs\n", doc->xrefs.size());

    return 0;
}
