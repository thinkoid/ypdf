// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-form-dump: diagnostic CLI listing every terminal AcroForm widget
// discovered by ypdf::model::acroform(), with page index, field type, rect,
// /AP and /DA flags, /AS state, /V value, and full dotted /T name.
//

#include <ypdf/model/acroform.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace io    = boost::iostreams;
namespace model = ypdf::model;

namespace {

std::string format_rect(const std::optional< model::rect_t > &r)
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

std::string quote_escaped(const std::string &s)
{
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
            out.push_back(char(c));
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\x%02x", unsigned(c));
            out += buf;
        } else {
            out.push_back(char(c));
        }
    }
    out.push_back('"');
    return out;
}

} // namespace

int main(int argc, char **argv)
{
    std::string password;
    const char *path = nullptr;

    for (int i = 1; i < argc; ++i) {
        if ((std::strcmp(argv[i], "--password") == 0 ||
             std::strcmp(argv[i], "-p") == 0) &&
            i + 1 < argc) {
            password = argv[++i];
        } else if (!path) {
            path = argv[i];
        } else {
            std::fprintf(stderr,
                         "usage: ypdf-form-dump [--password <pw>] <file.pdf>\n");
            return 2;
        }
    }

    if (!path) {
        std::fprintf(stderr,
                     "usage: ypdf-form-dump [--password <pw>] <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(path);

        auto doc = model::load(src.data(), src.data() + src.size(), password);
        if (!doc) {
            std::fprintf(stderr, "ypdf-form-dump: failed to load %s\n", path);
            return 1;
        }

        const auto af = model::acroform(*doc);

        std::printf("encrypted:%s xfa:%s perms:%s fields:%zu\n",
                    doc->crypt ? "yes" : "no",
                    af.has_xfa ? "yes" : "no",
                    af.has_perms ? "yes" : "no",
                    af.fields.size());

        for (size_t i = 0; i < af.fields.size(); ++i) {
            const auto &f = af.fields[i];
            std::string page_str = f.page >= 0 ? std::to_string(f.page + 1) : "-";
            const char *ft_str = f.ft.empty() ? "-" : f.ft.c_str();
            const char *as_str = f.as.empty() ? "-" : f.as.c_str();

            std::printf("%zu p:%s %s rect:%s ap:%d da:%d q:%d as:%s v:%s %s\n",
                        i + 1,
                        page_str.c_str(),
                        ft_str,
                        format_rect(f.rect).c_str(),
                        f.has_ap ? 1 : 0,
                        f.da.empty() ? 0 : 1,
                        f.q,
                        as_str,
                        quote_escaped(f.value).c_str(),
                        f.name.c_str());
        }

        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "ypdf-form-dump: %s\n", e.what());
        return 2;
    }
}
