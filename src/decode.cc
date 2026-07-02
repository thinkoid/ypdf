// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

// Implementation of the central filter dispatcher declared in
// <ypdf/stream/decode.hh>.
//
// Data flows source -> filter[0] -> ... -> reader, and boost::iostreams
// applies filters in reverse push order (consumer side first), so the /Filter
// chain is pushed back to front; a /Predictor decodes after its flate/lzw
// base codec, so it is pushed just before it.

#include <ypdf/stream/decode.hh>

#include <ypdf/parser/ast/name.hh>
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
    if (d.has(a))
        return &d.at(a);
    if (d.has(b))
        return &d.at(b);
    return nullptr;
}

// A filter parameter: <key> in <d>, resolved through <env>, if present and a
// T; <def> otherwise.  param< int > and param< bool > cover /DecodeParms.
template< typename T >
T
param(const ast::dict_t *d, const char *key, T def, const decode_env &env)
{
    if (d && d->has(key)) {
        const ast::obj_t v = env.resolve(d->at(key));
        if (const T *p = maybe_as< T >(v))
            return *p;
    }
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
filter_names(const ast::dict_t &dict, const decode_env &env)
{
    std::vector< ast::name_t > names;

    const ast::obj_t *f = find2(dict, "/Filter", "/F");
    if (!f)
        return names;

    const ast::obj_t v = env.resolve(*f);

    if (const auto *n = maybe_as< ast::name_t >(v)) {
        names.push_back(*n);
        return names;
    }

    const auto *a = maybe_as< ast::array_t >(v);
    if (!a)
        return {};

    for (const auto &x : *a) {
        const ast::obj_t r = env.resolve(x);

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
filter_parms(const ast::dict_t &dict, std::size_t n, const decode_env &env)
{
    std::vector< ast::obj_t > parms;

    if (const ast::obj_t *p = find2(dict, "/DecodeParms", "/DP")) {
        const ast::obj_t v = env.resolve(*p);

        if (const auto *a = maybe_as< ast::array_t >(v))
            for (const auto &x : *a)
                parms.push_back(env.resolve(x));
        else
            parms.push_back(v);
    }

    parms.resize(n);
    return parms;
}

// The /Filter chain zipped with its /DecodeParms: empty when there is no
// filter, nullopt when either entry is malformed.
using chain_t = std::vector< std::pair< ast::name_t, ast::obj_t > >;

std::optional< chain_t >
filter_chain(const ast::dict_t &dict, const decode_env &env)
{
    const auto names = filter_names(dict, env);
    if (!names)
        return {};

    auto parms = filter_parms(dict, names->size(), env);

    chain_t chain;
    chain.reserve(names->size());

    for (std::size_t i = 0; i < names->size(); ++i)
        chain.emplace_back((*names)[i], std::move(parms[i]));

    return chain;
}

// A /Predictor != 1 is a PNG/TIFF post-filter over flate/lzw; it decodes
// after its base codec, i.e. on the consumer side, so it is pushed BEFORE
// the base.
void
push_predictor(io::filtering_istream &s, const ast::dict_t *pd,
               const decode_env &env)
{
    const int pred = param(pd, "/Predictor", 1, env);
    if (pred == 1)
        return;

    const int cols = param(pd, "/Columns", 1, env);
    const int clrs = param(pd, "/Colors", 1, env);
    const int bpc = param(pd, "/BitsPerComponent", 8, env);

    if (pred == 2)
        s.push(iostreams::tiff_predictor_input_filter_t(cols, clrs, bpc));
    else
        s.push(iostreams::png_predictor_input_filter_t(cols, clrs, bpc));
}

void
push_ccittfax(io::filtering_istream &s, const ast::dict_t *pd,
              const ast::dict_t &dict, const decode_env &env)
{
    cf_params_t p{};

    p.k = param(pd, "/K", 0, env);
    p.end_of_line = param(pd, "/EndOfLine", false, env);
    p.encoded_byte_align = param(pd, "/EncodedByteAlign", false, env);
    p.columns = param(pd, "/Columns", 1728, env);
    p.rows = param(pd, "/Rows", 0, env);
    p.end_of_block = param(pd, "/EndOfBlock", true, env);
    p.black_is_1 = param(pd, "/BlackIs1", false, env);

    if (p.rows < 1)
        p.rows = param(&dict, "/Height", param(&dict, "/H", 0, env), env);

    s.push(iostreams::ccittfax_input_filter_t(p));
}

void
push_jbig2(io::filtering_istream &s, const ast::dict_t *pd,
           const decode_env &env)
{
    std::vector< unsigned char > globals;

    if (pd && pd->has("/JBIG2Globals")) {
        const std::string g = env.stream_bytes(pd->at("/JBIG2Globals"));
        globals.assign(g.begin(), g.end());
    }

    s.push(iostreams::jbig2_input_filter_t(globals));
}

// Push the single decode filter <n> (its params in <pd>).  Boost pushes
// consumer side first, so within flate/lzw the predictor precedes its base.
// Returns false for an unknown filter.
bool
push_named_filter(io::filtering_istream &s, const ast::name_t &n,
                  const ast::dict_t *pd, const ast::dict_t &dict,
                  const decode_env &env)
{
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
        push_predictor(s, pd, env);
        s.push(io::zlib_decompressor());
    }
    else if (name_is(n, "/LZWDecode", "/LZW")) {
        push_predictor(s, pd, env);
        s.push(iostreams::lzw_input_filter_t());
    }
    else if (name_is(n, "/CCITTFaxDecode", "/CCF")) {
        push_ccittfax(s, pd, dict, env);
    }
    else if (name_is(n, "/DCTDecode", "/DCT")) {
        s.push(iostreams::dct_input_filter_t());
    }
    else if (n == "/JBIG2Decode") {
        push_jbig2(s, pd, env);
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

bool
push_filters(boost::iostreams::filtering_istream &s, const ast::dict_t &dict,
             const decode_env &env)
{
    const auto chain = filter_chain(dict, env);
    if (!chain)
        return false;

    // Back to front: filter[0] must land nearest the source.  On a false
    // return the stream may hold a partial chain; callers discard it.
    for (const auto &[name, parms] : *chain | std::views::reverse)
        if (!push_named_filter(s, name, maybe_as< ast::dict_t >(parms), dict,
                               env))
            return false;

    return true;
}

std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const char *data,
                       std::size_t size, const decode_env &env)
{
    auto ptr = std::make_unique< io::filtering_istream >();

    if (!push_filters(*ptr, dict, env))
        return nullptr;

    ptr->push(io::array_source(data, size));
    return ptr;
}

std::optional< std::string >
decode(const ast::dict_t &dict, const std::string &raw, const decode_env &env)
{
    auto s = make_filtering_istream(dict, raw.data(), raw.size(), env);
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
