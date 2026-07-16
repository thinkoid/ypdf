// -*- mode: c++ -*-

#define BOOST_TEST_MODULE doc

#include <ypdf/model/doc.hh>
namespace ast = ypdf::parser::ast;

#include <boost/test/unit_test.hpp>

#include <cstdio>
#include <map>
#include <string>

BOOST_AUTO_TEST_SUITE(doc)

// Assemble a minimal single-section PDF (classic xref table + trailer) so the
// xref-driven document has a table to walk.  Objects must be added 1..N-1.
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

// Fetch object 1 (a stream) from a PDF whose obj-1 /Length is the indirect
// ref "2 0 R", with obj 2 holding the integer length.  Returns the fetched
// stream bytes.
static std::string fetch_stream(const std::string &data)
{
    pdf_builder b;
    b.add(1, "<< /Length 2 0 R >>\nstream\n" + data + "\nendstream");
    b.add(2, std::to_string(data.size()));
    b.add(3, "<< /Type /Catalog >>");
    const std::string pdf = b.finish(4, 3);

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_TEST(bool(doc));

    const ast::iobj_t &o = ypdf::model::fetch(*doc, ast::ref_t{ 1, 0 });
    BOOST_TEST(o.body.size() == 2u);
    BOOST_TEST(ast::is< ast::dict_t >(o.body[0]));
    BOOST_TEST(ast::is< ast::stream_t >(o.body[1]));

    // Memoized: a second fetch hands back the same node.
    const ast::iobj_t &o2 = ypdf::model::fetch(*doc, ast::ref_t{ 1, 0 });
    BOOST_TEST(&o == &o2);

    const auto &s = ast::as< ast::stream_t >(o.body[1]);
    return std::string(s.begin(), s.end());
}

// Clean data: marker scan would already be correct; the resolved /Length must
// reproduce the same bytes.
BOOST_AUTO_TEST_CASE(indirect_length_clean)
{
    const std::string data = "hello world";
    BOOST_TEST(fetch_stream(data) == data);
}

// The hazard: binary data legally contains an "endstream" sequence.  Marker
// scanning truncates (and the linear iobj parse then fails outright); the
// resolved indirect /Length must recover the whole stream.
BOOST_AUTO_TEST_CASE(indirect_length_embedded_endstream)
{
    const std::string data = "line1\nendstream-not-real\nline2";
    BOOST_TEST(data.find("endstream") != std::string::npos);
    BOOST_TEST(fetch_stream(data) == data);
}

// The chain-loaded document retains its trailer dictionary.
BOOST_AUTO_TEST_CASE(trailer_retained)
{
    pdf_builder b;
    b.add(1, "<< /Type /Catalog >>");
    const std::string pdf = b.finish(2, 1);

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_TEST(bool(doc));

    BOOST_TEST(!doc->trailer.empty());
    BOOST_TEST(ast::has(doc->trailer, "/Root"));

    const auto &root = ast::at(doc->trailer, "/Root");
    BOOST_TEST(ast::is< ast::ref_t >(root));
    BOOST_TEST((ast::as< ast::ref_t >(root) == ast::ref_t{ 1, 0 }));
}

// The /Root the loaded document ended up with, as an object number.
static int root_num(const std::string &pdf)
{
    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_TEST(bool(doc));

    BOOST_TEST(ast::has(doc->trailer, "/Root"));
    const auto &root = ast::at(doc->trailer, "/Root");

    BOOST_TEST(ast::is< ast::ref_t >(root));
    return ast::as< ast::ref_t >(root).num;
}

// Point startxref past the end of the file: the chain is unusable, so load()
// must fall back to the linear scan.
static std::string break_startxref(std::string pdf)
{
    const auto i = pdf.rfind("startxref\n");
    BOOST_REQUIRE(i != std::string::npos);

    const auto off = i + sizeof "startxref\n" - 1;
    return pdf.replace(off, pdf.find('\n', off) - off, "999999999");
}

// The scan path recovers the trailer too: the sweep passes it on its way
// through the file, so a document with a broken chain still knows its /Root.
BOOST_AUTO_TEST_CASE(scan_trailer_retained)
{
    pdf_builder b;
    b.add(1, "<< /Type /Catalog >>");

    BOOST_TEST(root_num(break_startxref(b.finish(2, 1))) == 1);
}

// Two update sections, and the chain is broken -- so the sweep sees both
// trailers, oldest first.  The newest (last) one speaks for the document, the
// same newest-wins policy the xref entries follow.
BOOST_AUTO_TEST_CASE(scan_trailer_newest_wins)
{
    // Offsets are deliberately bogus: the sweep ignores the xref tables (it
    // records where it actually finds the objects) and reads only the trailers.
    const std::string pdf =
        "%PDF-1.7\n"
        "1 0 obj\n<< /Type /Catalog >>\nendobj\n"
        "xref\n0 1\n0000000000 65535 f \n"
        "trailer\n<< /Size 2 /Root 1 0 R >>\nstartxref\n0\n%%EOF\n"
        "2 0 obj\n<< /Type /Catalog >>\nendobj\n"
        "xref\n0 1\n0000000000 65535 f \n"
        "trailer\n<< /Size 3 /Root 2 0 R /Prev 0 >>\nstartxref\n0\n%%EOF\n";

    BOOST_TEST(root_num(pdf) == 2);
}

// Broken chain and no trailer at all: the sweep synthesizes the /Root from
// the object that is a /Type /Catalog.
BOOST_AUTO_TEST_CASE(scan_catalog_synthesized)
{
    const std::string pdf =
        "%PDF-1.7\n"
        "1 0 obj\n<< /Length 5 >>\nstream\nhello\nendstream\nendobj\n"
        "2 0 obj\n<< /Type /Catalog >>\nendobj\n"
        "startxref\n999999999\n%%EOF\n";

    BOOST_TEST(root_num(pdf) == 2);
}

// Two catalogs: the newest (last swept) one wins, the same policy as the
// entries and trailers.
BOOST_AUTO_TEST_CASE(scan_catalog_newest_wins)
{
    const std::string pdf =
        "%PDF-1.7\n"
        "1 0 obj\n<< /Type /Catalog >>\nendobj\n"
        "2 0 obj\n<< /Type /Catalog >>\nendobj\n"
        "startxref\n999999999\n%%EOF\n";

    BOOST_TEST(root_num(pdf) == 2);
}

// A /Root-less trailer is kept for its /Encrypt and /ID; the synthesized
// /Root is added to it, not substituted for it.
BOOST_AUTO_TEST_CASE(scan_catalog_added_to_rootless_trailer)
{
    const std::string pdf =
        "%PDF-1.7\n"
        "1 0 obj\n<< /Type /Catalog >>\nendobj\n"
        "xref\n0 1\n0000000000 65535 f \n"
        "trailer\n<< /Size 2 /ID [ <00> <00> ] >>\n"
        "startxref\n999999999\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_TEST(bool(doc));

    BOOST_TEST(ast::has(doc->trailer, "/ID"));

    BOOST_TEST(ast::has(doc->trailer, "/Root"));
    const auto &root = ast::at(doc->trailer, "/Root");

    BOOST_TEST(ast::is< ast::ref_t >(root));
    BOOST_TEST((ast::as< ast::ref_t >(root) == ast::ref_t{ 1, 0 }));
}

BOOST_AUTO_TEST_SUITE_END()
