// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-dump-xref: the XREF-DRIVEN counterpart to ypdf-dump.  It resolves every
// object via the xref catalog -- following /Prev and extracting objects packed
// in compressed object streams (ObjStm) -- then emits them in xpdf pdfobjdump's
// canonical form.  Unlike the linear sweep, this should reach ObjStm-contained
// objects and dedup incremental updates (newest version wins).
//

#include <ypdf/model/doc.hh>
#include "canonical_dump.hh"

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
        std::fprintf(stderr, "usage: dump-xref <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(argv[1]);

        auto doc = ypdf::model::load(src.data(), src.data() + src.size());
        if (!doc)
            return 1; // no usable xref

        std::vector< std::tuple< int, int, std::string > > lines;
        for (const auto &x : doc->xrefs) { // one entry per object, newest wins
            if (ast::is< ast::free_xref_t >(x))
                continue;
            const int num = x.ref().num, gen = x.ref().gen;

            const ast::iobj_t &o = ypdf::model::fetch(*doc, x);
            if (o.body.empty())
                continue; // unresolved (a resolved body has at least one object)

            lines.emplace_back(num, gen, dump::render_body(o.body));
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
        std::fprintf(stderr, "dump-xref: %s\n", e.what());
        return 2;
    }
}
