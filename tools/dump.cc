// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-dump: emit ypdf's LINEAR-SWEEP parse in xpdf pdfobjdump's canonical
// form, for the cross-parser oracle.  (The xref-driven counterpart is
// ypdf-dump-xref, which also resolves object streams.)
//

#include <ypdf/parser.hh>
#include <ypdf/canonical_dump.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <algorithm>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

namespace ast  = ypdf::parser::ast;
namespace io   = boost::iostreams;
namespace dump = ypdf::dump;

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: dump <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(argv[1]);

        const char *first = src.data();
        const char *iter  = first;
        const char *last  = first + src.size();

        std::vector< ast::iobj_t > objs;
        if (!ypdf::parse(first, iter, last, objs))
            return 1;

        std::vector< std::tuple< int, int, std::string > > lines;
        for (const auto &iobj : objs) {
            const auto &ref = iobj.xref.ref();
            lines.emplace_back(ref.num, ref.gen, dump::render_body(iobj.body));
        }

        std::sort(lines.begin(), lines.end(), [](const auto &a, const auto &b) {
            if (std::get< 0 >(a) != std::get< 0 >(b))
                return std::get< 0 >(a) < std::get< 0 >(b);
            return std::get< 1 >(a) < std::get< 1 >(b);
        });

        for (const auto &l : lines)
            std::printf("%d %d obj %s endobj\n", std::get< 0 >(l),
                        std::get< 1 >(l), std::get< 2 >(l).c_str());
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "dump: %s\n", e.what());
        return 2;
    }
}
