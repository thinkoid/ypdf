// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

#define BOOST_TEST_MODULE acroform

#include <ypdf/model/acroform.hh>

#include <boost/test/unit_test.hpp>

#include <cstdio>
#include <map>
#include <string>

namespace ast   = ypdf::parser::ast;
namespace model = ypdf::model;

namespace {

struct pdf_builder_t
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

} // namespace

BOOST_AUTO_TEST_SUITE(acroform_suite)

// Nested /Kids inheritance (/T dotted names, /FT, /DA, /Q, /MaxLen),
// merged widgets, /P vs /Annots page matching, and /XFA + /Perms flags.
BOOST_AUTO_TEST_CASE(nested_kids_inheritance_and_flags)
{
    pdf_builder_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 5 0 R /Perms << /UR3 1 >> >>");
    b.add(2, "<< /Type /Pages /Count 2 /Kids [ 3 0 R 4 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Annots [ 7 0 R 8 0 R ] >>");
    b.add(4, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Annots [ 9 0 R ] >>");
    b.add(5, "<< /Fields [ 6 0 R ] /DA (/Helv 10 Tf 0 g) /Q 2 /XFA [ (preamble) 10 0 R ] >>");
    // Parent container field carrying /T, /FT, /DA (inherited by children).
    b.add(6, "<< /T (topmostSubform[0]) /FT /Tx /Kids [ 7 0 R 8 0 R 9 0 R ] >>");
    // Child 7: inherits /FT, /DA, /Q; resolves page via /Annots (no /P).
    b.add(7, "<< /Subtype /Widget /T (first_name) /Rect [ 36 700 200 714 ] /V (Ada) /MaxLen 20 >>");
    // Child 8: overrides /DA and /Q, has explicit /P and UTF-16BE /T ("café").
    b.add(8, "<< /Subtype /Widget /T <FEFF00630061006600E9> /Rect [ 210 700 350 714 ] "
             "/DA (/Cour 9 Tf 0 0 1 rg) /Q 1 /P 3 0 R /TU (Coffee field) >>");
    // Child 9: on page 2 (via /Annots), has an /AP /N stream.
    b.add(9, "<< /Subtype /Widget /T (ssn) /Rect [ 36 650 150 664 ] /Ff 16777216 "
             "/MaxLen 9 /AP << /N 10 0 R >> >>");
    b.add(10, "<< /Type /XObject /Subtype /Form /BBox [ 0 0 114 14 ] /Length 0 >>\nstream\n\nendstream");

    const std::string pdf = b.finish(11, 1);
    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto af = model::acroform(*doc);
    BOOST_TEST(af.has_xfa);
    BOOST_TEST(af.has_perms);
    BOOST_TEST(af.da == "/Helv 10 Tf 0 g");
    BOOST_TEST(af.q == 2);
    BOOST_REQUIRE(af.fields.size() == 3u);

    const auto &f0 = af.fields[0];
    BOOST_TEST(f0.name == "topmostSubform[0].first_name");
    BOOST_TEST(f0.ft == "/Tx");
    BOOST_TEST(f0.da == "/Helv 10 Tf 0 g");
    BOOST_TEST(f0.q == 2);
    BOOST_TEST(f0.max_len == 20);
    BOOST_TEST(f0.value == "Ada");
    BOOST_TEST(f0.page == 0);
    BOOST_TEST((f0.page_ref == ast::ref_t{ 3, 0 }));
    BOOST_TEST(!f0.has_ap);
    BOOST_REQUIRE(f0.rect.has_value());
    BOOST_TEST((*f0.rect == model::rect_t{ 36, 700, 200, 714 }));

    const auto &f1 = af.fields[1];
    BOOST_TEST(f1.name == "topmostSubform[0].caf\xc3\xa9");
    BOOST_TEST(f1.alt_name == "Coffee field");
    BOOST_TEST(f1.da == "/Cour 9 Tf 0 0 1 rg");
    BOOST_TEST(f1.q == 1);
    BOOST_TEST(f1.page == 0);

    const auto &f2 = af.fields[2];
    BOOST_TEST(f2.name == "topmostSubform[0].ssn");
    BOOST_TEST(f2.page == 1);
    BOOST_TEST((f2.page_ref == ast::ref_t{ 4, 0 }));
    BOOST_TEST(f2.has_ap);
    BOOST_TEST(f2.max_len == 9);
    BOOST_TEST((f2.ff & (1 << 24)) != 0);
}

// Split field/widget dicts (radio button group) with /AP /N state subdicts.
BOOST_AUTO_TEST_CASE(split_radio_group_widgets)
{
    pdf_builder_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] /Annots [ 6 0 R 7 0 R ] >>");
    b.add(4, "<< /Fields [ 5 0 R ] >>");
    // Parent radio group field: /FT /Btn, /Ff 32768 (Radio), /V /Single.
    b.add(5, "<< /T (filing_status) /FT /Btn /Ff 32768 /V /Single /Kids [ 6 0 R 7 0 R ] >>");
    // Widget 1: Single (checked)
    b.add(6, "<< /Subtype /Widget /Parent 5 0 R /Rect [ 50 600 62 612 ] "
             "/AS /Single /AP << /N << /Single 8 0 R /Off 9 0 R >> >> >>");
    // Widget 2: MFJ (unchecked)
    b.add(7, "<< /Subtype /Widget /Parent 5 0 R /Rect [ 50 580 62 592 ] "
             "/AS /Off /AP << /N << /MFJ 8 0 R /Off 9 0 R >> >> >>");
    b.add(8, "<< /Type /XObject /Subtype /Form /BBox [ 0 0 12 12 ] /Length 0 >>\nstream\n\nendstream");
    b.add(9, "<< /Type /XObject /Subtype /Form /BBox [ 0 0 12 12 ] /Length 0 >>\nstream\n\nendstream");

    const std::string pdf = b.finish(10, 1);
    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto af = model::acroform(*doc);
    BOOST_TEST(!af.has_xfa);
    BOOST_TEST(!af.has_perms);
    BOOST_REQUIRE(af.fields.size() == 2u);

    BOOST_TEST(af.fields[0].name == "filing_status");
    BOOST_TEST((af.fields[0].ref == ast::ref_t{ 6, 0 }));
    BOOST_TEST((af.fields[0].field_ref == ast::ref_t{ 5, 0 }));
    BOOST_TEST(af.fields[0].ft == "/Btn");
    BOOST_TEST(af.fields[0].value == "/Single");
    BOOST_TEST(af.fields[0].as == "/Single");
    BOOST_TEST(af.fields[0].has_ap);
    BOOST_REQUIRE(af.fields[0].on_states.size() == 1u);
    BOOST_TEST(af.fields[0].on_states[0] == "/Single");

    BOOST_TEST(af.fields[1].name == "filing_status");
    BOOST_TEST((af.fields[1].ref == ast::ref_t{ 7, 0 }));
    BOOST_TEST((af.fields[1].field_ref == ast::ref_t{ 5, 0 }));
    BOOST_TEST(af.fields[1].as == "/Off");
    BOOST_REQUIRE(af.fields[1].on_states.size() == 1u);
    BOOST_TEST(af.fields[1].on_states[0] == "/MFJ");
}

// Cyclic /Kids references must terminate without infinite recursion.
BOOST_AUTO_TEST_CASE(cyclic_kids_guarded)
{
    pdf_builder_t b;
    b.add(1, "<< /Type /Catalog /Pages 2 0 R /AcroForm 4 0 R >>");
    b.add(2, "<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>");
    b.add(3, "<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 612 792 ] >>");
    b.add(4, "<< /Fields [ 5 0 R ] >>");
    b.add(5, "<< /T (A) /Kids [ 6 0 R 7 0 R ] >>");
    b.add(6, "<< /T (B) /Kids [ 5 0 R ] >>"); // cycle back to 5
    b.add(7, "<< /T (leaf) /FT /Tx /Rect [ 0 0 100 20 ] >>");

    const std::string pdf = b.finish(8, 1);
    auto doc = model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto af = model::acroform(*doc);
    BOOST_REQUIRE(af.fields.size() == 1u);
    BOOST_TEST(af.fields[0].name == "A.leaf");
}

BOOST_AUTO_TEST_SUITE_END()
