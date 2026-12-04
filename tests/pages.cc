// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE pages

#include <ypdf/model/pages.hh>
namespace ast   = ypdf::parser::ast;
namespace model = ypdf::model;

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>
namespace io = boost::iostreams;

#include <boost/test/unit_test.hpp>

#include <cstdio>
#include <map>
#include <string>

BOOST_AUTO_TEST_SUITE(pages)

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

static std::string zlib(const std::string &in)
{
    io::filtering_istream s;
    s.push(io::zlib_compressor());
    s.push(io::array_source(in.data(), in.size()));
    return std::string(std::istreambuf_iterator< char >(s),
                       std::istreambuf_iterator< char >());
}

// Nested page tree with inheritable /MediaBox, /Resources, and /Rotate, plus
// child overrides and indirect /CropBox.
BOOST_AUTO_TEST_CASE(nested_tree_and_inheritance)
{
    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R 4 0 R ] /Count 3 "
             "/MediaBox [ 0 0 612 792 ] /Resources 8 0 R /Rotate 90 >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R >>");
    b.add(4, "<< /Type /Pages /Parent 2 0 R /Kids [ 5 0 R 6 0 R ] /Count 2 "
             "/Rotate -90 >>");
    b.add(5, "<< /Type /Page /Parent 4 0 R /CropBox 7 0 R >>");
    b.add(6, "<< /Type /Page /Parent 4 0 R /MediaBox [ 0 0 100.5 200.5 ] "
             "/Rotate 180 /Resources << /XObject << >> >> >>");
    b.add(7, "[ 10 20 300 400 ]");
    b.add(8, "<< /Font << >> >>");
    const std::string pdf = b.finish(9, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 3u);

    // Page 0 (obj 3): inherits MediaBox, Resources, Rotate=90 from root /Pages.
    BOOST_TEST((ps[0].ref == ast::ref_t{ 3, 0 }));
    BOOST_REQUIRE(ps[0].media_box.has_value());
    BOOST_TEST((*ps[0].media_box == model::rect_t{ 0, 0, 612, 792 }));
    BOOST_TEST(!ps[0].crop_box.has_value());
    BOOST_REQUIRE(ps[0].resources != nullptr);
    BOOST_TEST(ast::has(*ps[0].resources, "/Font"));
    BOOST_TEST(ps[0].rotate == 90);

    // Page 1 (obj 5): inherits MediaBox & Resources from root, Rotate=-90->270
    // from node 4, own indirect CropBox.
    BOOST_TEST((ps[1].ref == ast::ref_t{ 5, 0 }));
    BOOST_REQUIRE(ps[1].media_box.has_value());
    BOOST_TEST((*ps[1].media_box == model::rect_t{ 0, 0, 612, 792 }));
    BOOST_REQUIRE(ps[1].crop_box.has_value());
    BOOST_TEST((*ps[1].crop_box == model::rect_t{ 10, 20, 300, 400 }));
    BOOST_TEST(ps[1].rotate == 270);

    // Page 2 (obj 6): overrides MediaBox, Rotate, and Resources.
    BOOST_TEST((ps[2].ref == ast::ref_t{ 6, 0 }));
    BOOST_REQUIRE(ps[2].media_box.has_value());
    BOOST_TEST((*ps[2].media_box == model::rect_t{ 0, 0, 100.5, 200.5 }));
    BOOST_TEST(ps[2].rotate == 180);
    BOOST_REQUIRE(ps[2].resources != nullptr);
    BOOST_TEST(ast::has(*ps[2].resources, "/XObject"));
}

// Cyclic /Kids must terminate and still yield the reachable leaf pages.
BOOST_AUTO_TEST_CASE(cyclic_kids_terminates)
{
    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R 4 0 R ] /Count 2 >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 100 100 ] >>");
    b.add(4, "<< /Type /Pages /Parent 2 0 R /Kids [ 2 0 R 5 0 R ] /Count 1 >>");
    b.add(5, "<< /Type /Page /Parent 4 0 R /MediaBox [ 0 0 200 200 ] >>");
    const std::string pdf = b.finish(6, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 2u);
    BOOST_TEST((ps[0].ref == ast::ref_t{ 3, 0 }));
    BOOST_TEST((ps[1].ref == ast::ref_t{ 5, 0 }));
}

// /Contents: absent, single stream, and array of compressed/uncompressed streams.
BOOST_AUTO_TEST_CASE(page_contents_single_and_array)
{
    const std::string part1 = "BT /F1 12 Tf ET";
    const std::string part2_raw = "q 1 0 0 1 0 0 cm Q";
    const std::string part2_z = zlib(part2_raw);

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R 4 0 R 5 0 R ] /Count 3 "
             "/MediaBox [ 0 0 612 792 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R >>"); // no /Contents
    b.add(4, "<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>");
    b.add(5, "<< /Type /Page /Parent 2 0 R /Contents [ 6 0 R 7 0 R ] >>");
    b.add(6, "<< /Length " + std::to_string(part1.size()) + " >>\nstream\n" +
             part1 + "\nendstream");
    b.add(7, "<< /Filter /FlateDecode /Length " + std::to_string(part2_z.size()) +
             " >>\nstream\n" + part2_z + "\nendstream");
    const std::string pdf = b.finish(8, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 3u);

    const auto c0 = model::contents(*doc, ps[0]);
    BOOST_REQUIRE(c0.has_value());
    BOOST_TEST(c0->empty());

    const auto c1 = model::contents(*doc, ps[1]);
    BOOST_REQUIRE(c1.has_value());
    BOOST_TEST(*c1 == part1);

    const auto c2 = model::contents(*doc, ps[2]);
    BOOST_REQUIRE(c2.has_value());
    BOOST_TEST(*c2 == part1 + "\n" + part2_raw);
}

// effective_crop_box clips /CropBox to /MediaBox per ISO 32000-1 §14.11.2.1
// and falls back to /MediaBox when /CropBox is absent or disjoint.
BOOST_AUTO_TEST_CASE(effective_crop_box_clipping)
{
    model::page_t p;
    p.media_box = model::rect_t{ 0, 0, 612, 792 };

    // Absent -> MediaBox.
    BOOST_TEST((*model::effective_crop_box(p) == model::rect_t{ 0, 0, 612, 792 }));

    // Larger than MediaBox -> clipped to MediaBox.
    p.crop_box = model::rect_t{ 0, 0, 792, 1224 };
    BOOST_TEST((*model::effective_crop_box(p) == model::rect_t{ 0, 0, 612, 792 }));

    // Partial overlap -> intersection.
    p.crop_box = model::rect_t{ 100, -50, 700, 500 };
    BOOST_TEST((*model::effective_crop_box(p) == model::rect_t{ 100, 0, 612, 500 }));

    // Disjoint -> falls back to MediaBox.
    p.crop_box = model::rect_t{ 700, 800, 900, 1000 };
    BOOST_TEST((*model::effective_crop_box(p) == model::rect_t{ 0, 0, 612, 792 }));
}

BOOST_AUTO_TEST_SUITE_END()
