// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-sweep: a parse-coverage probe.  One PDF in, one result line out, exit
// code = outcome.  It runs ypdf's linear indirect-object sweep (no xref, no
// decoding -- pure structural reach) and reports how far it got.
//
// One file per process by design: the triage harness isolates hangs/crashes
// with `timeout`, so a bad file can't take the whole run down.
//
//   <status> objs=<N> off=<byte> next=<byte|eof> <basename>
//
// status: ok    parsed cleanly to end-of-file
//         fail  the sweep returned false (off/next = where it stopped)
//         error ypdf threw (e.g. bad_get, std::stol, runtime_error)
//

#include <ypdf/parser.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

namespace ast = ypdf::parser::ast;
namespace io  = boost::iostreams;

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: sweep <file.pdf>\n");
        return 2;
    }

    const char *path = argv[1];
    const char *base = std::strrchr(path, '/');
    base             = base ? base + 1 : path;

    try {
        io::mapped_file_source src(path);

        const char *first = src.data();
        const char *iter  = first;
        const char *last  = first + src.size();

        std::vector< ast::iobj_t > objs;

        const bool ok = ypdf::parse(first, iter, last, objs);

        char next[8];
        if (iter != last)
            std::snprintf(next, sizeof next, "0x%02x", (unsigned char)*iter);
        else
            std::snprintf(next, sizeof next, "eof");

        std::printf("%-5s objs=%-5zu off=%-9ld next=%-4s %s\n",
                    ok ? "ok" : "fail", objs.size(),
                    static_cast< long >(iter - first), next, base);

        return ok ? 0 : 1;
    } catch (const std::exception &e) {
        std::printf("error objs=0     off=-1        next=-    %s  (%s)\n", base,
                    e.what());
        return 2;
    }
}
