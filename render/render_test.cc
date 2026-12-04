// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE render

#include "render.hh"
namespace model  = ypdf::model;
namespace render = ypdf::render;

#include <boost/test/unit_test.hpp>

#include <cstdio>
#include <map>
#include <string>

BOOST_AUTO_TEST_SUITE(render_suite)

struct pdf_builder
{
    std::string buf = "%PDF-1.7\n";
    std::map< int, size_t > off;

    void add(int n, const std::string &body)
    {
        off[n] = buf.size();
        buf += std::to_string(n) + " 0 obj\n" + body + "\nendobj\n";
    }

    std::string finish(int size, int root)
    {
        const size_t xo = buf.size();
        buf += "xref\n0 " + std::to_string(size) + "\n";
        buf += "0000000000 65535 f \n";
        for (int n = 1; n < size; ++n) {
            char e[32];
            std::snprintf(e, sizeof e, "%010zu 00000 n \n", off[n]);
            buf += e;
        }
        buf += "trailer\n<< /Size " + std::to_string(size) + " /Root " +
               std::to_string(root) + " 0 R >>\nstartxref\n" +
               std::to_string(xo) + "\n%%EOF\n";
        return buf;
    }
};

// Fill a red square at PDF bottom-left (10, 10) .. (50, 50) on a 100x100 page
// at 72 dpi (1 pt = 1 px): verify white corner, red square at Cairo (30, 70),
// and rotation 90° moves it to Cairo (30, 30).
BOOST_AUTO_TEST_CASE(vector_fill_and_rotation)
{
    const std::string ops = "1 0 0 rg 10 10 40 40 re f";

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R ] /Count 1 /MediaBox [ 0 0 100 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>");
    b.add(4, "<< /Length " + std::to_string(ops.size()) + " >>\nstream\n" +
             ops + "\nendstream");
    const std::string pdf = b.finish(5, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 1u);

    // 0 degrees: PDF (30, 30) -> Cairo (30, 70).
    render::options_t opts;
    opts.dpi = 72.0;
    const auto s0 = render::render_page(*doc, ps[0], opts);
    BOOST_REQUIRE(s0.width == 100 && s0.height == 100);

    // ARGB32: 0xAARRGGBB -> white = 0xffffffff, red = 0xffff0000.
    BOOST_TEST(s0.pixels[5 * 100 + 5] == 0xffffffffu);
    BOOST_TEST(s0.pixels[70 * 100 + 30] == 0xffff0000u);

    // 90 degrees CW: PDF (30, 30) -> Cairo (30, 30).
    opts.extra_rotate = 90;
    const auto s90 = render::render_page(*doc, ps[0], opts);
    BOOST_REQUIRE(s90.width == 100 && s90.height == 100);
    BOOST_TEST(s90.pixels[30 * 100 + 30] == 0xffff0000u);
    BOOST_TEST(s90.pixels[70 * 100 + 30] == 0xffffffffu);
}

// Pending W clip applies after painting / on 'n', restricting subsequent fills.
BOOST_AUTO_TEST_CASE(clip_path_restricts_fill)
{
    const std::string ops =
        "0 0 50 100 re W n "
        "0 0 1 rg 0 0 100 100 re f";

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R ] /Count 1 /MediaBox [ 0 0 100 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>");
    b.add(4, "<< /Length " + std::to_string(ops.size()) + " >>\nstream\n" +
             ops + "\nendstream");
    const std::string pdf = b.finish(5, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    render::options_t opts;
    opts.dpi = 72.0;
    const auto s = render::render_page(*doc, model::pages(*doc)[0], opts);
    BOOST_REQUIRE(s.width == 100 && s.height == 100);

    // Left half (x=25) is blue; right half (x=75) remains white.
    BOOST_TEST(s.pixels[50 * 100 + 25] == 0xff0000ffu);
    BOOST_TEST(s.pixels[50 * 100 + 75] == 0xffffffffu);
}

BOOST_AUTO_TEST_SUITE_END()
