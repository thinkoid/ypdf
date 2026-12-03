// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-page-dump: the ypdf side of the Layer 3 (page-tree) oracle.
//
// Walks /Root -> /Pages -> /Kids via ypdf::model::pages() and emits one
// canonical line per 1-based page:
//
//   <page> <num> <gen> media:<x1>,<y1>,<x2>,<y2> crop:<x1>,<y1>,<x2>,<y2> rot:<deg> contents:<len> fnv1a:<hash>
//
// Coordinates are normalized (x1 <= x2, y1 <= y2) and formatted %.2f to match
// pdfinfo -box; /CropBox defaults to /MediaBox when unset (ISO 32000-1 7.7.3.3).
//

#include <ypdf/model/pages.hh>
#include "canonical_dump.hh"

#include <boost/iostreams/device/mapped_file.hpp>

#include <algorithm>
#include <cstdio>
#include <string>

namespace dump  = ypdf::dump;
namespace io    = boost::iostreams;
namespace model = ypdf::model;

namespace {

std::string
format_rect(const std::optional< model::rect_t > &r)
{
    if (!r)
        return "-";

    const double x1 = std::min(r->x1, r->x2) + 0.0;
    const double y1 = std::min(r->y1, r->y2) + 0.0;
    const double x2 = std::max(r->x1, r->x2) + 0.0;
    const double y2 = std::max(r->y1, r->y2) + 0.0;

    char buf[96];
    std::snprintf(buf, sizeof buf, "%.2f,%.2f,%.2f,%.2f", x1, y1, x2, y2);
    return buf;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: ypdf-page-dump <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(argv[1]);

        auto doc = model::load(src.data(), src.data() + src.size());
        if (!doc)
            return 1;

        const auto ps = model::pages(*doc);
        if (ps.empty())
            return 1;

        for (size_t i = 0; i < ps.size(); ++i) {
            const auto &p = ps[i];
            const auto crop = p.crop_box ? p.crop_box : p.media_box;
            const auto bytes = model::contents(*doc, p);

            std::printf("%zu %d %d media:%s crop:%s rot:%d ",
                        i + 1, p.ref.num, p.ref.gen,
                        format_rect(p.media_box).c_str(),
                        format_rect(crop).c_str(),
                        p.rotate);

            if (bytes) {
                const uint64_t h = dump::fnv1a(bytes->data(), bytes->size());
                std::printf("contents:%zu fnv1a:%016llx\n",
                            bytes->size(), (unsigned long long)h);
            } else {
                std::printf("contents:err\n");
            }
        }

        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "ypdf-page-dump: %s\n", e.what());
        return 2;
    }
}
