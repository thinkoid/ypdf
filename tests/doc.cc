// -*- mode: c++ -*-

#define BOOST_TEST_MODULE doc

#include <ypdf/model/doc.hh>
#include <ypdf/model/pages.hh>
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

// A big-endian 16-bit field of an xref-stream entry (/W [ 1 2 1 ]).
static std::string be16(size_t v)
{
    return { char((v >> 8) & 0xff), char(v & 0xff) };
}

// A hybrid-reference file: the classic table covers only the visible objects
// and the trailer's /XRefStm names an xref stream locating the hidden ones --
// here object 4, inside the object stream 2.  Following the key is the only
// way object 4 resolves at all.
BOOST_AUTO_TEST_CASE(hybrid_xrefstm_followed)
{
    std::string pdf = "%PDF-1.7\n";

    const size_t off1 = pdf.size();
    pdf += "1 0 obj\n<< /Type /Catalog >>\nendobj\n";

    // Object 4 sits at index 0 of the object stream: "4 0" pairs, then bodies.
    const std::string pairs = "4 0 ";
    const std::string inner = "<< /Hidden 1 >>";
    const size_t off2 = pdf.size();
    pdf += "2 0 obj\n<< /Type /ObjStm /N 1 /First " +
           std::to_string(pairs.size()) + " /Length " +
           std::to_string(pairs.size() + inner.size()) + " >>\nstream\n" + pairs +
           inner + "\nendstream\nendobj\n";

    // The xref stream (object 3) lists objects 2..4: the two streams by
    // offset, object 4 as compressed (in object stream 2, index 0).
    const size_t off3 = pdf.size();
    std::string rows;
    rows += '\x01'; rows += be16(off2); rows += '\x00';
    rows += '\x01'; rows += be16(off3); rows += '\x00';
    rows += '\x02'; rows += be16(2);    rows += '\x00';
    pdf += "3 0 obj\n<< /Type /XRef /Size 5 /W [ 1 2 1 ] /Index [ 2 3 ] "
           "/Length " + std::to_string(rows.size()) + " >>\nstream\n" +
           rows + "\nendstream\nendobj\n";

    const size_t xo = pdf.size();
    char e[32];
    std::snprintf(e, sizeof e, "%010zu 00000 n \n", off1);
    pdf += "xref\n0 2\n0000000000 65535 f \n";
    pdf += e;
    pdf += "trailer\n<< /Size 5 /Root 1 0 R /XRefStm " +
           std::to_string(off3) + " >>\nstartxref\n" + std::to_string(xo) +
           "\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_TEST(bool(doc));

    // The classic trailer speaks for the document, not the stream's dict.
    BOOST_TEST(ast::has(doc->trailer, "/XRefStm"));

    const ast::iobj_t &o = ypdf::model::fetch(*doc, ast::ref_t{ 4, 0 });
    BOOST_REQUIRE(o.body.size() == 1u);
    BOOST_TEST(ast::is< ast::dict_t >(o.body[0]));
    BOOST_TEST(ast::has(ast::as< ast::dict_t >(o.body[0]), "/Hidden"));
}

// The same object number in the classic section and its /XRefStm stream: the
// classic entry wins (stock reads the table before the stream, first wins).
BOOST_AUTO_TEST_CASE(hybrid_classic_entry_wins)
{
    std::string pdf = "%PDF-1.7\n";

    const size_t shadow = pdf.size();
    pdf += "1 0 obj\n<< /Which /Shadow >>\nendobj\n";

    const size_t classic = pdf.size();
    pdf += "1 0 obj\n<< /Which /Classic >>\nendobj\n";

    // The stream claims object 1 is the shadow copy; the classic table below
    // says otherwise.
    const size_t off3 = pdf.size();
    std::string rows;
    rows += '\x01'; rows += be16(shadow); rows += '\x00';
    rows += '\x01'; rows += be16(off3);   rows += '\x00';
    pdf += "3 0 obj\n<< /Type /XRef /Size 4 /W [ 1 2 1 ] /Index [ 1 1 3 1 ] "
           "/Length " + std::to_string(rows.size()) + " >>\nstream\n" +
           rows + "\nendstream\nendobj\n";

    const size_t xo = pdf.size();
    char e[32];
    std::snprintf(e, sizeof e, "%010zu 00000 n \n", classic);
    pdf += "xref\n0 2\n0000000000 65535 f \n";
    pdf += e;
    pdf += "trailer\n<< /Size 4 /Root 1 0 R /XRefStm " +
           std::to_string(off3) + " >>\nstartxref\n" + std::to_string(xo) +
           "\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_TEST(bool(doc));

    const ast::iobj_t &o = ypdf::model::fetch(*doc, ast::ref_t{ 1, 0 });
    BOOST_REQUIRE(o.body.size() == 1u);
    BOOST_REQUIRE(ast::is< ast::dict_t >(o.body[0]));

    const auto &which = ast::at(ast::as< ast::dict_t >(o.body[0]), "/Which");
    BOOST_TEST(ast::is< ast::name_t >(which));
    BOOST_TEST((ast::as< ast::name_t >(which) == "/Classic"));
}

// An out-of-range /XRefStm offset is ignored, like an out-of-range /Prev: the
// chain load still succeeds on the classic table alone.
BOOST_AUTO_TEST_CASE(hybrid_bogus_xrefstm_ignored)
{
    std::string pdf = "%PDF-1.7\n";

    const size_t off1 = pdf.size();
    pdf += "1 0 obj\n<< /Type /Catalog >>\nendobj\n";

    const size_t xo = pdf.size();
    char e[32];
    std::snprintf(e, sizeof e, "%010zu 00000 n \n", off1);
    pdf += "xref\n0 2\n0000000000 65535 f \n";
    pdf += e;
    pdf += "trailer\n<< /Size 2 /Root 1 0 R /XRefStm 999999999 >>\n"
           "startxref\n" + std::to_string(xo) + "\n%%EOF\n";

    BOOST_TEST(root_num(pdf) == 1);
}

// Out-of-range xref offsets (negative or past EOF) must not seek out of bounds:
// fetch() returns an empty-bodied object cleanly.
BOOST_AUTO_TEST_CASE(out_of_range_xref_offset_rejected)
{
    pdf_builder b;
    b.add(1, "<< /Type /Catalog >>");
    const std::string pdf = b.finish(2, 1);

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const ast::xref_t past{ ast::basic_xref_t{ { 98, 0 }, off_t(pdf.size() + 100) } };
    const ast::xref_t neg{ ast::basic_xref_t{ { 99, 0 }, off_t(-10) } };

    BOOST_TEST(ypdf::model::fetch(*doc, past).body.empty());
    BOOST_TEST(ypdf::model::fetch(*doc, neg).body.empty());
}

// Out-of-range ObjStm /First or relative object offset must fail cleanly
// without advancing past the decoded buffer.
BOOST_AUTO_TEST_CASE(out_of_range_objstm_offset_rejected)
{
    std::string pdf = "%PDF-1.7\n";

    const size_t off1 = pdf.size();
    pdf += "1 0 obj\n<< /Type /Catalog >>\nendobj\n";

    // Object 4 claims relative offset 9999 past the end of the decoded stream.
    const std::string pairs = "4 9999 ";
    const std::string inner = "42";
    const size_t off2 = pdf.size();
    pdf += "2 0 obj\n<< /Type /ObjStm /N 1 /First " +
           std::to_string(pairs.size()) + " /Length " +
           std::to_string(pairs.size() + inner.size()) + " >>\nstream\n" +
           pairs + inner + "\nendstream\nendobj\n";

    const size_t off3 = pdf.size();
    std::string rows;
    rows += '\x01'; rows += be16(off1); rows += '\x00';
    rows += '\x01'; rows += be16(off2); rows += '\x00';
    rows += '\x01'; rows += be16(off3); rows += '\x00';
    rows += '\x02'; rows += be16(2);    rows += '\x00';
    pdf += "3 0 obj\n<< /Type /XRef /Size 5 /Root 1 0 R /W [ 1 2 1 ] "
           "/Index [ 1 4 ] /Length " + std::to_string(rows.size()) +
           " >>\nstream\n" + rows + "\nendstream\nendobj\nstartxref\n" +
           std::to_string(off3) + "\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    BOOST_TEST(ypdf::model::fetch(*doc, ast::ref_t{ 4, 0 }).body.empty());
}

// Multiple objects packed in one ObjStm: all resolve and the container is
// decoded/indexed once into doc.objstms.
BOOST_AUTO_TEST_CASE(objstm_multi_object_cached)
{
    std::string pdf = "%PDF-1.7\n";

    const size_t off1 = pdf.size();
    pdf += "1 0 obj\n<< /Type /Catalog >>\nendobj\n";

    const std::string pairs = "4 0 5 3 ";
    const std::string inner = "11 22";
    const size_t off2 = pdf.size();
    pdf += "2 0 obj\n<< /Type /ObjStm /N 2 /First " +
           std::to_string(pairs.size()) + " /Length " +
           std::to_string(pairs.size() + inner.size()) + " >>\nstream\n" +
           pairs + inner + "\nendstream\nendobj\n";

    const size_t off3 = pdf.size();
    std::string rows;
    rows += '\x01'; rows += be16(off1); rows += '\x00';
    rows += '\x01'; rows += be16(off2); rows += '\x00';
    rows += '\x01'; rows += be16(off3); rows += '\x00';
    rows += '\x02'; rows += be16(2);    rows += '\x00';
    rows += '\x02'; rows += be16(2);    rows += '\x01';
    pdf += "3 0 obj\n<< /Type /XRef /Size 6 /Root 1 0 R /W [ 1 2 1 ] "
           "/Index [ 1 5 ] /Length " + std::to_string(rows.size()) +
           " >>\nstream\n" + rows + "\nendstream\nendobj\nstartxref\n" +
           std::to_string(off3) + "\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto &o4 = ypdf::model::fetch(*doc, ast::ref_t{ 4, 0 });
    const auto &o5 = ypdf::model::fetch(*doc, ast::ref_t{ 5, 0 });

    BOOST_REQUIRE(o4.body.size() == 1u);
    BOOST_REQUIRE(o5.body.size() == 1u);
    BOOST_TEST(ast::as< int >(o4.body[0]) == 11);
    BOOST_TEST(ast::as< int >(o5.body[0]) == 22);
    BOOST_TEST(doc->objstms.size() == 1u);
    BOOST_TEST(doc->objstms.count(2) == 1u);
}

// A stale generation reference must not resolve to the live generation or
// poison the cache for it.
BOOST_AUTO_TEST_CASE(stale_generation_rejected)
{
    std::string pdf = "%PDF-1.7\n";
    const size_t off1 = pdf.size();
    pdf += "1 2 obj\n42\nendobj\n";

    const size_t xo = pdf.size();
    char e[32];
    std::snprintf(e, sizeof e, "%010zu 00002 n \n", off1);
    pdf += "xref\n0 2\n0000000000 65535 f \n";
    pdf += e;
    pdf += "trailer\n<< /Size 2 >>\nstartxref\n" + std::to_string(xo) + "\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    // Stale generation first -- must fail without poisoning cache[1].
    BOOST_TEST(ypdf::model::fetch(*doc, ast::ref_t{ 1, 0 }).body.empty());

    // Live generation -- must still succeed.
    const auto &live = ypdf::model::fetch(*doc, ast::ref_t{ 1, 2 });
    BOOST_REQUIRE(live.body.size() == 1u);
    BOOST_TEST(ast::as< int >(live.body[0]) == 42);

    // Stale generation after live is cached -- must still fail.
    BOOST_TEST(ypdf::model::fetch(*doc, ast::ref_t{ 1, 0 }).body.empty());
}

// model::resolve handles direct values, single refs, chained refs, cycles,
// dangling refs, and stream-pair resolution.
BOOST_AUTO_TEST_CASE(resolve_and_resolve_stream)
{
    pdf_builder b;
    b.add(1, "<< /Direct 10 /One 2 0 R /Chain 3 0 R /Cycle 5 0 R /Dead 99 0 R "
             "/Stm 7 0 R /StmChain 8 0 R >>");
    b.add(2, "20");
    b.add(3, "4 0 R");
    b.add(4, "30");
    b.add(5, "6 0 R");
    b.add(6, "5 0 R");
    b.add(7, "<< /Length 5 >>\nstream\nhello\nendstream");
    b.add(8, "7 0 R");
    const std::string pdf = b.finish(9, 1);

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto *root = ypdf::model::resolve_if< ast::dict_t >(
        *doc, doc->trailer, "/Root");
    BOOST_REQUIRE(root != nullptr);

    const int *direct = ypdf::model::resolve_if< int >(*doc, *root, "/Direct");
    BOOST_REQUIRE(direct != nullptr);
    BOOST_TEST(*direct == 10);

    const int *one = ypdf::model::resolve_if< int >(*doc, *root, "/One");
    BOOST_REQUIRE(one != nullptr);
    BOOST_TEST(*one == 20);

    const int *chain = ypdf::model::resolve_if< int >(*doc, *root, "/Chain");
    BOOST_REQUIRE(chain != nullptr);
    BOOST_TEST(*chain == 30);

    // Cycle and dangling ref must terminate and return nullptr.
    BOOST_TEST(ypdf::model::resolve(*doc, *root, "/Cycle") == nullptr);
    BOOST_TEST(ypdf::model::resolve(*doc, *root, "/Dead") == nullptr);
    BOOST_TEST(ypdf::model::resolve(*doc, *root, "/Missing") == nullptr);

    // Wrong target type -> nullptr.
    BOOST_TEST(ypdf::model::resolve_if< ast::name_t >(*doc, *root, "/One") == nullptr);

    // Stream resolution (direct ref and chained ref).
    const auto s1 = ypdf::model::resolve_stream(*doc, ast::at(*root, "/Stm"));
    BOOST_REQUIRE(s1.has_value());
    BOOST_TEST(std::string(s1->data->begin(), s1->data->end()) == "hello");

    const auto s2 = ypdf::model::resolve_stream(*doc, ast::at(*root, "/StmChain"));
    BOOST_REQUIRE(s2.has_value());
    BOOST_TEST(s2->dict == s1->dict);
    BOOST_TEST(s2->data == s1->data);

    // Non-stream object and cycle fail cleanly.
    BOOST_TEST(!ypdf::model::resolve_stream(*doc, ast::at(*root, "/One")).has_value());
    BOOST_TEST(!ypdf::model::resolve_stream(*doc, ast::at(*root, "/Cycle")).has_value());
}

// Leading bytes before %PDF- (within the first 1024 bytes, ISO 32000-2 §7.5.2):
// xref offsets are relative to the %PDF- header, so load() slices from there.
BOOST_AUTO_TEST_CASE(offset_start_before_pdf_header)
{
    pdf_builder b;
    b.add(1, "<< /Type /Catalog >>");
    const std::string pdf = "# leading junk before header\r\n" + b.finish(2, 1);

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    const auto *root = ypdf::model::resolve_if< ast::dict_t >(
        *doc, doc->trailer, "/Root");
    BOOST_REQUIRE(root != nullptr);
    const auto *type = ast::get_if< ast::name_t >(*root, "/Type");
    BOOST_REQUIRE(type != nullptr);
    BOOST_TEST(*type == "/Catalog");
}

// A corrupt (or ciphertext) FlateDecode ObjStm must degrade cleanly to an
// empty object instead of letting boost::iostreams::zlib_error escape fetch()
// or pages().
BOOST_AUTO_TEST_CASE(corrupt_objstm_does_not_throw)
{
    std::string pdf = "%PDF-1.7\n";

    // Object 1: corrupt FlateDecode ObjStm (garbage bytes instead of zlib data).
    const std::string garbage = "not-valid-zlib-ciphertext-bytes!!";
    const size_t off1 = pdf.size();
    pdf += "1 0 obj\n<< /Type /ObjStm /Filter /FlateDecode /N 1 /First 4 /Length " +
           std::to_string(garbage.size()) + " >>\nstream\n" + garbage +
           "\nendstream\nendobj\n";

    // Object 2: Catalog pointing /Pages to compressed object 3 inside ObjStm 1.
    const size_t off2 = pdf.size();
    pdf += "2 0 obj\n<< /Type /Catalog /Pages 3 0 R >>\nendobj\n";

    // Object 4: XRef stream placing obj 1, obj 2 (basic) and obj 3 (in ObjStm 1, index 0).
    const size_t off4 = pdf.size();
    std::string xdata;
    xdata += std::string{ '\x00', '\x00', '\x00', '\x00' }; // 0: free
    xdata += '\x01' + be16(off1) + '\x00';                  // 1: basic
    xdata += '\x01' + be16(off2) + '\x00';                  // 2: basic
    xdata += '\x02' + be16(1)    + '\x00';                  // 3: ObjStm 1, idx 0
    xdata += '\x01' + be16(off4) + '\x00';                  // 4: xref stream

    pdf += "4 0 obj\n<< /Type /XRef /Size 5 /W [ 1 2 1 ] /Root 2 0 R /Length " +
           std::to_string(xdata.size()) + " >>\nstream\n" + xdata +
           "\nendstream\nendobj\nstartxref\n" + std::to_string(off4) +
           "\n%%EOF\n";

    auto doc = ypdf::model::load(pdf.data(), pdf.data() + pdf.size());
    BOOST_REQUIRE(bool(doc));

    BOOST_CHECK_NO_THROW({
        const ast::iobj_t &o = ypdf::model::fetch(*doc, ast::ref_t{ 3, 0 });
        BOOST_TEST(o.body.empty());
    });
    BOOST_CHECK_NO_THROW({
        const auto ps = ypdf::model::pages(*doc);
        BOOST_TEST(ps.empty());
    });
}

BOOST_AUTO_TEST_SUITE_END()
