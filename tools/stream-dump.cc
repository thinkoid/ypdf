// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-stream-dump: the ypdf side of the lossless decode oracle, mirroring
// xpdf's pdfstreamdump.  Resolves every in-use object via the xref catalog and,
// for each stream whose filter chain is fully lossless, DECODES it through the
// central /Filter dispatcher and emits a canonical line:
//
//   <num> <gen> <decoded-len> fnv1a:<hash>
//
// Streams whose chain names a lossy image codec (DCTDecode/JPXDecode) are
// skipped -- those are not bit-identical across decoders (handled by SSIM image
// comparison elsewhere).  A stream the dispatcher cannot decode is skipped, so
// the oracle diff surfaces it as a missing line rather than a bogus hash.
//

#include <ypdf/model/doc.hh>
#include "canonical_dump.hh"
#include <ypdf/stream/decode.hh>
// Library-internal chain representation, used to skip lossy codecs before
// decoding; fine here because the tool ships with the library.
#include "../src/filter_chain.hh"

#include <boost/iostreams/device/mapped_file.hpp>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace ast  = ypdf::parser::ast;
namespace io   = boost::iostreams;
namespace dump = ypdf::dump;

namespace {

bool name_is_lossy(const ast::name_t &n)
{
    return n == "/DCTDecode" || n == "/DCT" || n == "/JPXDecode" || n == "/JPX";
}

bool chain_is_lossy(const ypdf::stream::chain_t &chain)
{
    return std::any_of(chain.begin(), chain.end(),
                       [](const auto &link) { return name_is_lossy(link.name); });
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: stream-dump <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(argv[1]);

        auto doc = ypdf::model::load(src.data(), src.data() + src.size());
        if (!doc)
            return 1; // no usable xref

        // Follow indirect refs in the chains (filter params, /JBIG2Globals).
        const auto resolve = [&doc](const ast::ref_t &r) {
            return &ypdf::model::fetch(*doc, r);
        };

        std::vector< std::tuple< int, int, unsigned long long, uint64_t > > lines;

        for (const auto &x : doc->xrefs) { // one entry per object, newest wins
            if (ast::is< ast::free_xref_t >(x))
                continue;
            const int num = x.ref().num, gen = x.ref().gen;

            const ast::iobj_t &o = ypdf::model::fetch(*doc, x);
            if (o.body.size() != 2 || !ast::is< ast::dict_t >(o.body[0]) ||
                !ast::is< ast::stream_t >(o.body[1]))
                continue; // not a stream object

            const auto &dict = ast::as< ast::dict_t >(o.body[0]);
            const auto &st   = ast::as< ast::stream_t >(o.body[1]);

            // Skip malformed chains and lossy codecs, matching pdfstreamdump.
            const auto chain = ypdf::stream::make_filter_chain(dict, resolve);
            if (!chain || chain_is_lossy(*chain))
                continue;

            std::string raw(st.begin(), st.end());
            auto decoded = ypdf::stream::decode(dict, raw, resolve);
            if (!decoded)
                continue; // unknown filter or decode failure

            lines.emplace_back(num, gen, (unsigned long long)decoded->size(),
                               dump::fnv1a(decoded->data(), decoded->size()));
        }

        std::sort(lines.begin(), lines.end());

        for (const auto &l : lines)
            std::printf("%d %d %llu fnv1a:%016llx\n", std::get< 0 >(l),
                        std::get< 1 >(l), std::get< 2 >(l),
                        (unsigned long long)std::get< 3 >(l));
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "stream-dump: %s\n", e.what());
        return 2;
    }
}
