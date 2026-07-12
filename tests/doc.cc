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

BOOST_AUTO_TEST_SUITE_END()
