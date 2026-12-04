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

// /ToUnicode CMap parser: beginbfchar, beginbfrange (scalar and array), and
// UTF-16BE surrogate pair decoding.
BOOST_AUTO_TEST_CASE(tounicode_cmap_parsing)
{
    const std::string cmap =
        "2 beginbfchar\n"
        "<01> <0041>\n"
        "<02> <D83DDE00>\n"
        "endbfchar\n"
        "2 beginbfrange\n"
        "<10> <12> <0061>\n"
        "<20> <21> [<00660069> <005A>]\n"
        "endbfrange\n";

    const auto m = render::parse_tounicode_cmap(cmap);
    BOOST_REQUIRE(m.count(0x01u) == 1u);
    BOOST_TEST(m.at(0x01u) == "A");
    BOOST_REQUIRE(m.count(0x02u) == 1u);
    BOOST_TEST(m.at(0x02u) == "\xF0\x9F\x98\x80"); // U+1F600
    BOOST_TEST(m.at(0x10u) == "a");
    BOOST_TEST(m.at(0x11u) == "b");
    BOOST_TEST(m.at(0x12u) == "c");
    BOOST_TEST(m.at(0x20u) == "fi");
    BOOST_TEST(m.at(0x21u) == "Z");
}

// Text rendering draws dark pixels inside the text box; headless extraction
// and case-insensitive search find matches across pages and produce valid
// highlight rectangles.
BOOST_AUTO_TEST_CASE(text_render_extract_and_search)
{
    const std::string ops1 =
        "BT /F1 24 Tf 10 40 Td (Hello World) Tj ET";
    const std::string ops2 =
        "BT /F1 18 Tf 10 60 Td [(hello) -200 (again)] TJ ET";

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R 4 0 R ] /Count 2 /MediaBox [ 0 0 200 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 7 0 R >> >> /Contents 5 0 R >>");
    b.add(4, "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 7 0 R >> >> /Contents 6 0 R >>");
    b.add(5, "<< /Length " + std::to_string(ops1.size()) + " >>\nstream\n" + ops1 + "\nendstream");
    b.add(6, "<< /Length " + std::to_string(ops2.size()) + " >>\nstream\n" + ops2 + "\nendstream");
    b.add(7, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    const std::string pdf = b.finish(8, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 2u);

    render::font_cache_t fc;

    // Headless text extraction.
    const auto t0 = render::extract_page_text(*doc, ps[0], fc);
    BOOST_TEST(t0.text.find("Hello World") != std::string::npos);

    // Case-insensitive search across both pages.
    const auto hits = render::search_document(*doc, ps, fc, "hello");
    BOOST_REQUIRE(hits.size() == 2u);
    BOOST_TEST(hits[0].page_idx == 0);
    BOOST_TEST(hits[1].page_idx == 1);
    BOOST_REQUIRE(!hits[0].rects.empty());
    BOOST_TEST(hits[0].rects[0].x2 > hits[0].rects[0].x1);
    BOOST_TEST(hits[0].rects[0].y2 > hits[0].rects[0].y1);

    // Render page 0 with highlight overlay and verify non-white pixels landed.
    render::options_t opts;
    opts.dpi = 72.0;
    std::vector< render::highlight_t > hls{ { hits[0].rects[0], true } };
    const auto surf = render::render_page(*doc, ps[0], opts, &fc, &hls);
    BOOST_REQUIRE(surf.width == 200 && surf.height == 100);

    size_t non_white = 0;
    for (uint32_t px : surf.pixels)
        if (px != 0xffffffffu)
            ++non_white;
    BOOST_TEST(non_white > 100u);
}

// 2x2 DeviceRGB Image XObject mapped via cm to 100x100: top row (red, green),
// bottom row (blue, yellow) -- proves orientation and color mapping.
BOOST_AUTO_TEST_CASE(image_xobject_rgb_orientation)
{
    const std::string ops = "q 100 0 0 100 0 0 cm /Im1 Do Q";
    const std::string rgb(
        "\xff\x00\x00\x00\xff\x00"   // row 0 (top): red, green
        "\x00\x00\xff\xff\xff\x00",  // row 1 (bottom): blue, yellow
        12);

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R ] /Count 1 /MediaBox [ 0 0 100 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im1 5 0 R >> >> /Contents 4 0 R >>");
    b.add(4, "<< /Length " + std::to_string(ops.size()) + " >>\nstream\n" + ops + "\nendstream");
    b.add(5, "<< /Type /XObject /Subtype /Image /Width 2 /Height 2 "
             "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Length 12 >>\nstream\n" +
             rgb + "\nendstream");
    const std::string pdf = b.finish(6, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    render::options_t opts;
    opts.dpi = 72.0;
    const auto s = render::render_page(*doc, model::pages(*doc)[0], opts);
    BOOST_REQUIRE(s.width == 100 && s.height == 100);

    // Sample centers of all four 50x50 quadrants (Cairo top-left origin).
    BOOST_TEST(s.pixels[25 * 100 + 25] == 0xffff0000u); // top-left: red
    BOOST_TEST(s.pixels[25 * 100 + 75] == 0xff00ff00u); // top-right: green
    BOOST_TEST(s.pixels[75 * 100 + 25] == 0xff0000ffu); // bottom-left: blue
    BOOST_TEST(s.pixels[75 * 100 + 75] == 0xffffff00u); // bottom-right: yellow
}

// Indexed palette + /SMask + 1-bit /ImageMask + inline image (BI ... ID ... EI).
BOOST_AUTO_TEST_CASE(image_indexed_smask_mask_and_inline)
{
    // Left half: 2x1 Indexed red/blue with SMask (left=0 transparent, right=255 opaque)
    //   -> left stays white, right becomes pure blue.
    // Right half: inline 2x1 RGB image (left=green, right=black).
    const std::string ops =
        "q 50 0 0 100 0 0 cm /ImIdx Do Q "
        "q 50 0 0 100 50 0 cm BI /W 2 /H 1 /BPC 8 /CS /RGB /L 6 ID "
        + std::string("\x00\xff\x00\x00\x00\x00", 6) + " EI Q";

    const std::string idx_data("\x40", 1);  // 1-bit pixels: 0 (red), 1 (blue)
    const std::string smask_data("\x00\xff", 2); // alpha: 0 (left), 255 (right)

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R ] /Count 1 /MediaBox [ 0 0 100 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Resources << /XObject << /ImIdx 5 0 R >> >> /Contents 4 0 R >>");
    b.add(4, "<< /Length " + std::to_string(ops.size()) + " >>\nstream\n" + ops + "\nendstream");
    b.add(5, "<< /Type /XObject /Subtype /Image /Width 2 /Height 1 "
             "/ColorSpace [ /Indexed /DeviceRGB 1 <FF00000000FF> ] "
             "/BitsPerComponent 1 /SMask 6 0 R /Length 1 >>\nstream\n" +
             idx_data + "\nendstream");
    b.add(6, "<< /Type /XObject /Subtype /Image /Width 2 /Height 1 "
             "/ColorSpace /DeviceGray /BitsPerComponent 8 /Length 2 >>\nstream\n" +
             smask_data + "\nendstream");
    const std::string pdf = b.finish(7, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    render::options_t opts;
    opts.dpi = 72.0;
    const auto s = render::render_page(*doc, model::pages(*doc)[0], opts);
    BOOST_REQUIRE(s.width == 100 && s.height == 100);

    // x=12: red masked to 0% alpha -> white background shows through.
    BOOST_TEST(s.pixels[50 * 100 + 12] == 0xffffffffu);
    // x=37: blue at 100% alpha -> pure blue.
    BOOST_TEST(s.pixels[50 * 100 + 37] == 0xff0000ffu);
    // x=62: inline image left pixel -> pure green.
    BOOST_TEST(s.pixels[50 * 100 + 62] == 0xff00ff00u);
    // x=87: inline image right pixel -> pure black.
    BOOST_TEST(s.pixels[50 * 100 + 87] == 0xff000000u);
}

// 12-bpc packed grayscale samples (both explicit and inferred when /BPC and /CS
// are omitted, as allowed for JPXDecode), plus filtered downscaling.
BOOST_AUTO_TEST_CASE(image_12bpc_and_downscale_filter)
{
    // Left half: 2x1 12-bpc gray (0xFFF white, 0x000 black) with explicit BPC/CS.
    // Right half: 2x1 12-bpc gray (0x000 black, 0xFFF white) with omitted BPC/CS.
    // Bottom strip (y=0..10 in PDF -> y=90..100 in Cairo): 4x4 checkerboard
    //   downscaled into 2x2 device pixels -> averaged to mid-gray (~0x80).
    const std::string ops =
        "q 50 0 0 80 0 20 cm /Im12a Do Q "
        "q 50 0 0 80 50 20 cm /Im12b Do Q "
        "q 2 0 0 2 10 4 cm /ImChk Do Q";

    const std::string g12a("\xff\xf0\x00", 3); // 0xFFF, 0x000
    const std::string g12b("\x00\x0f\xff", 3); // 0x000, 0xFFF
    const std::string chk("\xaa\x55\xaa\x55", 4); // 4x4 1-bit checkerboard (1 byte/row)

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R ] /Count 1 /MediaBox [ 0 0 100 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Resources << /XObject << "
             "/Im12a 5 0 R /Im12b 6 0 R /ImChk 7 0 R >> >> /Contents 4 0 R >>");
    b.add(4, "<< /Length " + std::to_string(ops.size()) + " >>\nstream\n" + ops + "\nendstream");
    b.add(5, "<< /Type /XObject /Subtype /Image /Width 2 /Height 1 "
             "/ColorSpace /DeviceGray /BitsPerComponent 12 /Length 3 >>\nstream\n" +
             g12a + "\nendstream");
    b.add(6, "<< /Type /XObject /Subtype /Image /Width 2 /Height 1 "
             "/Decode [ 0 1 ] /Length 3 >>\nstream\n" +
             g12b + "\nendstream");
    b.add(7, "<< /Type /XObject /Subtype /Image /Width 4 /Height 4 "
             "/ColorSpace /DeviceGray /BitsPerComponent 1 /Length 4 >>\nstream\n" +
             chk + "\nendstream");
    const std::string pdf = b.finish(8, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    render::options_t opts;
    opts.dpi = 72.0;
    const auto s = render::render_page(*doc, model::pages(*doc)[0], opts);
    BOOST_REQUIRE(s.width == 100 && s.height == 100);

    // Explicit 12-bpc: left=white, right=black.
    BOOST_TEST(s.pixels[40 * 100 + 12] == 0xffffffffu);
    BOOST_TEST(s.pixels[40 * 100 + 37] == 0xff000000u);
    // Omitted BPC/CS 12-bpc: left=black, right=white.
    BOOST_TEST(s.pixels[40 * 100 + 62] == 0xff000000u);
    BOOST_TEST(s.pixels[40 * 100 + 87] == 0xffffffffu);
    // Downscaled 4x4 checkerboard into 2x2 device area at Cairo (10..12, 94..96):
    // smoothing produces mid-gray rather than pure 0 or 255.
    const uint32_t mid = s.pixels[95 * 100 + 10] & 0xffu;
    BOOST_TEST(mid > 32u);
    BOOST_TEST(mid < 224u);
}

// Optional Content Groups (/OCProperties /D /OFF): default-OFF layers suppress
// both /OC Form XObjects (via /OCMD) and /OC ... BDC ... EMC marked content,
// while leaving default-ON layers visible.
BOOST_AUTO_TEST_CASE(optional_content_default_off_hidden)
{
    const std::string page_ops =
        "/FmOff Do "
        "/FmOn Do "
        "/OC /LOff BDC "
        "0 0 1 rg 66 0 34 100 re f "
        "BT /F1 12 Tf 10 50 Td (Hidden) Tj ET "
        "EMC "
        "BT /F1 12 Tf 10 20 Td (Visible) Tj ET";
    const std::string fm_off = "1 0 0 rg 0 0 33 100 re f";
    const std::string fm_on  = "0 1 0 rg 33 0 33 100 re f";

    pdf_builder b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R "
             "/OCProperties << /OCGs [ 7 0 R 8 0 R ] /D << /OFF [ 7 0 R ] >> >> >>");
    b.add(2, "<< /Type /Pages /Kids [ 3 0 R ] /Count 1 /MediaBox [ 0 0 100 100 ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /Resources << "
             "/XObject << /FmOff 5 0 R /FmOn 6 0 R >> "
             "/Properties << /LOff 7 0 R >> "
             "/Font << /F1 10 0 R >> >> /Contents 4 0 R >>");
    b.add(4, "<< /Length " + std::to_string(page_ops.size()) + " >>\nstream\n" +
             page_ops + "\nendstream");
    b.add(5, "<< /Type /XObject /Subtype /Form /BBox [ 0 0 100 100 ] /OC 9 0 R "
             "/Length " + std::to_string(fm_off.size()) + " >>\nstream\n" +
             fm_off + "\nendstream");
    b.add(6, "<< /Type /XObject /Subtype /Form /BBox [ 0 0 100 100 ] /OC 8 0 R "
             "/Length " + std::to_string(fm_on.size()) + " >>\nstream\n" +
             fm_on + "\nendstream");
    b.add(7, "<< /Type /OCG /Name (OffLayer) >>");
    b.add(8, "<< /Type /OCG /Name (OnLayer) >>");
    b.add(9, "<< /Type /OCMD /OCGs [ 7 0 R ] /P /AnyOn >>");
    b.add(10, "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    const std::string pdf = b.finish(11, 1);

    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto ps = model::pages(*doc);
    BOOST_REQUIRE(ps.size() == 1u);

    render::options_t opts;
    opts.dpi = 72.0;
    const auto s = render::render_page(*doc, ps[0], opts);
    BOOST_REQUIRE(s.width == 100 && s.height == 100);

    // Left third (/FmOff via OCMD -> OFF): hidden, stays white.
    BOOST_TEST(s.pixels[50 * 100 + 15] == 0xffffffffu);
    // Middle third (/FmOn -> ON): visible green.
    BOOST_TEST(s.pixels[50 * 100 + 50] == 0xff00ff00u);
    // Right third (/OC /LOff BDC -> OFF): hidden, stays white.
    BOOST_TEST(s.pixels[50 * 100 + 85] == 0xffffffffu);

    // Headless text extraction also skips default-OFF marked content.
    render::font_cache_t fc;
    const auto txt = render::extract_page_text(*doc, ps[0], fc);
    BOOST_TEST(txt.text.find("Visible") != std::string::npos);
    BOOST_TEST(txt.text.find("Hidden") == std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
