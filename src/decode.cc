// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

// Implementation of the central filter dispatcher declared in
// <ypdf/stream/decode.hh>; the chain representation it builds is internal,
// declared in filter_chain.hh.
//
// Data flows source -> filter[0] -> ... -> reader, and boost::iostreams
// applies filters in reverse push order (consumer side first), so the /Filter
// chain is pushed back to front; a /Predictor decodes after its flate/lzw
// base codec, so it is pushed just before it.
//
// Resolution happens in one place: make_filter_chain() collapses every indirect
// reference the chain needs -- /Filter, /DecodeParms, the values inside each
// parms dict, the /JBIG2Globals bytes, the CCITTFax /Height fallback -- so
// the pushers below it read only concrete values.

#include <ypdf/stream/decode.hh>
#include "filter_chain.hh"

#include <ypdf/stream.hh>

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>

#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace ypdf::stream {
namespace {

namespace io = boost::iostreams;

// A typed view of an object that may hold something else: &value if <o> holds
// a T, null otherwise.
template< typename T >
const T *
maybe_as(const ast::obj_t &o)
{
    return ast::is< T >(o) ? &ast::as< T >(o) : nullptr;
}

// The first of <a>, <b> present in <d>; null when neither is.
const ast::obj_t *
find2(const ast::dict_t &d, const char *a, const char *b)
{
    if (ast::has(d, a))
        return &ast::at(d, a);
    if (ast::has(d, b))
        return &ast::at(d, b);
    return nullptr;
}

// Collapse a possibly-indirect value to a concrete object: a resolvable ref
// becomes the referenced object's value, an unresolvable one a null.
ast::obj_t
resolve_value(const ast::obj_t &o, const resolve_fn &resolve)
{
    if (const auto *r = maybe_as< ast::ref_t >(o)) {
        if (resolve)
            if (const ast::iobj_t *io = resolve(*r); io && !io->body.empty())
                return io->body[0];

        return ast::obj_t(ast::null_t{});
    }

    return o;
}

// A filter parameter: <key> in <d>, if present and a T; <def> otherwise.
// The dict comes out of make_filter_chain(), so the values are already concrete.
template< typename T >
T
param(const ast::dict_t &d, const char *key, T def)
{
    if (ast::has(d, key))
        if (const T *p = maybe_as< T >(ast::at(d, key)))
            return *p;

    return def;
}

bool
name_is(const ast::name_t &n, const char *full, const char *abbr)
{
    return n == full || n == abbr;
}

// The /Filter (or /F) chain as a list of names: empty when there is no
// filter, nullopt when the entry is malformed (neither a name nor an array of
// names).
std::optional< std::vector< ast::name_t > >
filter_names(const ast::dict_t &dict, const resolve_fn &resolve)
{
    std::vector< ast::name_t > names;

    const ast::obj_t *f = find2(dict, "/Filter", "/F");
    if (!f)
        return names;

    const ast::obj_t v = resolve_value(*f, resolve);

    if (const auto *n = maybe_as< ast::name_t >(v)) {
        names.push_back(*n);
        return names;
    }

    const auto *a = maybe_as< ast::array_t >(v);
    if (!a)
        return {};

    for (const auto &x : *a) {
        const ast::obj_t r = resolve_value(x, resolve);

        const auto *n = maybe_as< ast::name_t >(r);
        if (!n)
            return {};

        names.push_back(*n);
    }

    return names;
}

// The /DecodeParms (or /DP) entries, resolved, padded with nulls to <n> --
// parallel to the filter chain.
std::vector< ast::obj_t >
filter_parms(const ast::dict_t &dict, std::size_t n, const resolve_fn &resolve)
{
    std::vector< ast::obj_t > parms;

    if (const ast::obj_t *p = find2(dict, "/DecodeParms", "/DP")) {
        const ast::obj_t v = resolve_value(*p, resolve);

        if (const auto *a = maybe_as< ast::array_t >(v))
            for (const auto &x : *a)
                parms.push_back(resolve_value(x, resolve));
        else
            parms.push_back(v);
    }

    parms.resize(n);
    return parms;
}

// A parms dict with every value collapsed to a concrete object: after this,
// no indirect reference remains in the link.
ast::dict_t
resolve_values(const ast::dict_t &d, const resolve_fn &resolve)
{
    ast::dict_t out;

    for (const auto &[k, v] : d)
        out.emplace_back(k, resolve_value(v, resolve));

    return out;
}

// The decoded bytes of a /JBIG2Globals stream: dereference it and run it
// through its own filter chain (best-effort raw when that fails), so
// compressed globals arrive decoded.
std::string
jbig2_globals(const ast::dict_t &pd, const resolve_fn &resolve)
{
    if (!ast::has(pd, "/JBIG2Globals") || !resolve)
        return {};

    const auto *r = maybe_as< ast::ref_t >(ast::at(pd, "/JBIG2Globals"));
    if (!r)
        return {};

    const ast::iobj_t *io = resolve(*r);
    if (!io || io->body.size() != 2 || !ast::is< ast::dict_t >(io->body[0]) ||
        !ast::is< ast::stream_t >(io->body[1]))
        return {};

    const auto &gd = ast::as< ast::dict_t >(io->body[0]);
    const auto &gs = ast::as< ast::stream_t >(io->body[1]);

    std::string raw(gs.begin(), gs.end());
    return decode(gd, raw, resolve).value_or(std::move(raw));
}

// The CCITTFax row-count fallback reads the image dict's /Height (or /H).
int
ccitt_height(const ast::dict_t &dict, const resolve_fn &resolve)
{
    for (const char *key : { "/Height", "/H" })
        if (ast::has(dict, key)) {
            const ast::obj_t v = resolve_value(ast::at(dict, key), resolve);
            if (const int *p = maybe_as< int >(v))
                return *p;
        }

    return 0;
}

// A /Predictor != 1 is a PNG/TIFF post-filter over flate/lzw; it decodes
// after its base codec, i.e. on the consumer side, so it is pushed BEFORE
// the base.  Returns false on invalid predictor parameters rather than letting
// untrusted dictionary values reach a filter constructor unchecked.
bool
push_predictor(io::filtering_istream &s, const ast::dict_t &pd)
{
    const int pred = param(pd, "/Predictor", 1);
    if (pred == 1)
        return true;

    if (pred != 2 && (pred < 10 || pred > 15))
        return false;

    const int cols = param(pd, "/Columns", 1);
    const int clrs = param(pd, "/Colors", 1);
    const int bpc = param(pd, "/BitsPerComponent", 8);

    if (cols <= 0 || clrs <= 0 || clrs > 32)
        return false;

    if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)
        return false;

    if (pred == 2)
        s.push(iostreams::tiff_predictor_input_filter_t(cols, clrs, bpc));
    else
        s.push(iostreams::png_predictor_input_filter_t(cols, clrs, bpc));

    return true;
}

void
push_ccittfax(io::filtering_istream &s, const ast::dict_t &pd)
{
    cf_params_t p{};

    p.k = param(pd, "/K", 0);
    p.end_of_line = param(pd, "/EndOfLine", false);
    p.encoded_byte_align = param(pd, "/EncodedByteAlign", false);
    p.columns = param(pd, "/Columns", 1728);
    p.rows = param(pd, "/Rows", 0); // /Height fallback folded in by the builder
    p.end_of_block = param(pd, "/EndOfBlock", true);
    p.black_is_1 = param(pd, "/BlackIs1", false);

    s.push(iostreams::ccittfax_input_filter_t(p));
}

void
push_jbig2(io::filtering_istream &s, const std::string &globals_)
{
    std::vector< unsigned char > globals(globals_.begin(), globals_.end());
    s.push(iostreams::jbig2_input_filter_t(globals));
}

// Push the single decode filter of <link>.  Boost pushes consumer side first,
// so within flate/lzw the predictor precedes its base.  Returns false for an
// unknown filter or invalid filter parameters.
bool
push_named_filter(io::filtering_istream &s, const link_t &link)
{
    const auto &n = link.name;
    const auto &pd = link.parms;

    if (name_is(n, "/ASCIIHexDecode", "/AHx")) {
        s.push(iostreams::asciihex_input_filter_t());
    }
    else if (name_is(n, "/ASCII85Decode", "/A85")) {
        s.push(iostreams::ascii85_input_filter_t());
    }
    else if (name_is(n, "/RunLengthDecode", "/RL")) {
        s.push(iostreams::runlength_input_filter_t());
    }
    else if (name_is(n, "/FlateDecode", "/Fl")) {
        if (!push_predictor(s, pd))
            return false;
        s.push(io::zlib_decompressor());
    }
    else if (name_is(n, "/LZWDecode", "/LZW")) {
        if (!push_predictor(s, pd))
            return false;
        const int early = param(pd, "/EarlyChange", 1);
        s.push(iostreams::lzw_input_filter_t(early));
    }
    else if (name_is(n, "/CCITTFaxDecode", "/CCF")) {
        push_ccittfax(s, pd);
    }
    else if (name_is(n, "/DCTDecode", "/DCT")) {
        s.push(iostreams::dct_input_filter_t());
    }
    else if (n == "/JBIG2Decode") {
        push_jbig2(s, link.jbig2_globals);
    }
    else if (n == "/JPXDecode") {
        s.push(iostreams::jpx_input_filter_t());
    }
    else {
        return false;
    }

    return true;
}

} // namespace

std::optional< chain_t >
make_filter_chain(const ast::dict_t &dict, const resolve_fn &resolve)
{
    const auto names = filter_names(dict, resolve);
    if (!names)
        return {};

    const auto parms = filter_parms(dict, names->size(), resolve);

    chain_t chain;
    chain.reserve(names->size());

    for (std::size_t i = 0; i < names->size(); ++i) {
        link_t link{ (*names)[i], {}, {} };

        if (const auto *pd = maybe_as< ast::dict_t >(parms[i])) {
            link.parms = resolve_values(*pd, resolve);

            if (link.name == "/JBIG2Decode")
                link.jbig2_globals = jbig2_globals(*pd, resolve);
        }

        // Fold the CCITTFax row-count fallback into the link, so the pusher
        // needs no access to the image dict.
        if (name_is(link.name, "/CCITTFaxDecode", "/CCF") &&
            param(link.parms, "/Rows", 0) < 1)
            ast::value(link.parms, "/Rows") = ast::obj_t(ccitt_height(dict, resolve));

        chain.push_back(std::move(link));
    }

    return chain;
}

bool
push_filters(boost::iostreams::filtering_istream &s, const chain_t &chain)
{
    // Back to front: filter[0] must land nearest the source.  On a false
    // return the stream may hold a partial chain; callers discard it.
    for (const auto &link : chain | std::views::reverse)
        if (!push_named_filter(s, link))
            return false;

    return true;
}

std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const char *data,
                       std::size_t size, const resolve_fn &resolve)
{
    const auto chain = make_filter_chain(dict, resolve);
    if (!chain)
        return nullptr;

    auto ptr = std::make_unique< io::filtering_istream >();

    if (!push_filters(*ptr, *chain))
        return nullptr;

    ptr->push(io::array_source(data, size));
    return ptr;
}

std::optional< std::string >
decode(const ast::dict_t &dict, const std::string &raw, const resolve_fn &resolve)
{
    auto s = make_filtering_istream(dict, raw.data(), raw.size(), resolve);
    if (!s)
        return std::nullopt;

    try {
        std::string out{ std::istreambuf_iterator< char >(*s),
                         std::istreambuf_iterator< char >() };
        if (s->bad())
            return std::nullopt;

        return out;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

} // namespace ypdf::stream
