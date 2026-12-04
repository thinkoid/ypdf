// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-render: headless PDF page renderer to PNG.
//
//     ypdf-render [--page N] [--dpi D] [--rotate deg] [-v] <file.pdf> <out.png>
//

#include "render.hh"

#include <ypdf/version.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace io     = boost::iostreams;
namespace model  = ypdf::model;
namespace render = ypdf::render;

static void usage(FILE *out = stderr)
{
    std::fprintf(out,
        "usage: ypdf-render [--page N] [--dpi D] [--rotate deg] [-v] "
        "[-V|--version] <file.pdf> <out.png>\n");
}

int main(int argc, char **argv)
{
    int page_num = 1;
    render::options_t opts;
    const char *in_path  = nullptr;
    const char *out_path = nullptr;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-V") == 0 || std::strcmp(argv[i], "--version") == 0) {
            std::printf("ypdf-render %s\n", YPDF_VERSION_STRING);
            return 0;
        } else if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (std::strcmp(argv[i], "--page") == 0 && i + 1 < argc) {
            page_num = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--dpi") == 0 && i + 1 < argc) {
            opts.dpi = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--rotate") == 0 && i + 1 < argc) {
            opts.extra_rotate = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "-v") == 0) {
            opts.verbose = true;
        } else if (!in_path) {
            in_path = argv[i];
        } else if (!out_path) {
            out_path = argv[i];
        } else {
            usage();
            return 2;
        }
    }

    if (!in_path || !out_path || page_num < 1) {
        usage();
        return 2;
    }

    try {
        io::mapped_file_source src(in_path);

        auto doc = model::load(src.data(), src.data() + src.size());
        if (!doc) {
            std::fprintf(stderr, "ypdf-render: %s: unable to load PDF\n", in_path);
            return 1;
        }

        const auto ps = model::pages(*doc);
        if (size_t(page_num) > ps.size()) {
            std::fprintf(stderr, "ypdf-render: page %d out of range (1..%zu)\n",
                         page_num, ps.size());
            return 1;
        }

        const auto surf = render::render_page(*doc, ps[size_t(page_num - 1)], opts);
        if (surf.empty() || !render::write_png(surf, out_path)) {
            std::fprintf(stderr, "ypdf-render: failed to render or write %s\n",
                         out_path);
            return 1;
        }

        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "ypdf-render: %s\n", e.what());
        return 2;
    }
}
