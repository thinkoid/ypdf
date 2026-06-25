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

#include <ypdf/parser.hh>
#include <ypdf/resolve.hh>
#include <ypdf/canonical_dump.hh>
#include <ypdf/stream/decode.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <algorithm>
#include <cstdio>
#include <set>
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

bool filter_is_lossy(const ast::obj_t &f, const ypdf::stream::decode_env &env)
{
    ast::obj_t r = env.resolve(f);
    if (ast::is< ast::name_t >(r))
        return name_is_lossy(ast::as< ast::name_t >(r));
    if (ast::is< ast::array_t >(r))
        for (const auto &e : ast::as< ast::array_t >(r)) {
            ast::obj_t re = env.resolve(e);
            if (ast::is< ast::name_t >(re) && name_is_lossy(ast::as< ast::name_t >(re)))
                return true;
        }
    return false;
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

        const char *first = src.data();
        const char *iter  = first;
        const char *last  = first + src.size();

        std::vector< ast::xref_t > catalog;
        if (!ypdf::parse(first, iter, last, catalog))
            return 1; // no usable xref

        ypdf::resolve::resolver_t r{ first, last, catalog };

        // Follow indirect refs for filter params; fetch raw bytes of referenced
        // streams (used for /JBIG2Globals).
        ypdf::stream::decode_env env;
        env.resolve = [&r](const ast::obj_t &o) -> ast::obj_t {
            if (ast::is< ast::ref_t >(o)) {
                ast::iobj_t io = r.fetch(ast::as< ast::ref_t >(o));
                if (!io.body.empty())
                    return io.body[0];
                return ast::obj_t(ast::null_t{});
            }
            return o;
        };
        env.stream_bytes = [&r](const ast::obj_t &o) -> std::string {
            if (!ast::is< ast::ref_t >(o))
                return {};
            ast::iobj_t io = r.fetch(ast::as< ast::ref_t >(o));
            if (io.body.size() == 2 && ast::is< ast::stream_t >(io.body[1])) {
                const auto &s = ast::as< ast::stream_t >(io.body[1]);
                return std::string(s.begin(), s.end());
            }
            return {};
        };

        std::vector< std::tuple< int, int, unsigned long long, uint64_t > > lines;
        std::set< int > seen;

        for (const auto &x : catalog) {
            if (ast::is< ast::free_xref_t >(x))
                continue;
            const int num = x.ref().num, gen = x.ref().gen;
            if (!seen.insert(num).second)
                continue; // dedup: newest occurrence wins

            ast::iobj_t o = r.fetch(x);
            if (o.body.size() != 2 || !ast::is< ast::dict_t >(o.body[0]) ||
                !ast::is< ast::stream_t >(o.body[1]))
                continue; // not a stream object

            const auto &dict = ast::as< ast::dict_t >(o.body[0]);
            const auto &st   = ast::as< ast::stream_t >(o.body[1]);

            // Skip lossy codecs, matching pdfstreamdump.
            if (dict.has("/Filter") && filter_is_lossy(dict.at("/Filter"), env))
                continue;
            if (dict.has("/F") && filter_is_lossy(dict.at("/F"), env))
                continue;

            std::string raw(st.begin(), st.end());
            auto decoded = ypdf::stream::decode(dict, raw, env);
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
