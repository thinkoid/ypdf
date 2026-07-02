// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

// Implementation of the central filter dispatcher declared in
// <ypdf/stream/decode.hh>.
//
// Filters are pushed onto a boost::iostreams::filtering_istream.  For an input
// chain boost applies filters in reverse push order, so the decode-order stages
// (filter[0] first on the raw bytes) are collected forward and pushed in
// reverse; a /Predictor stage decodes after its base codec, so it is appended
// right after the base and thus pushed just before it.

#include <ypdf/stream/decode.hh>

#include <ypdf/parser/ast/name.hh>
#include <ypdf/stream.hh>

#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/filter/zlib.hpp>

#include <iterator>
#include <memory>
#include <vector>

namespace ypdf::stream {

namespace {

int param_int(const ast::dict_t *d, const char *key, int def,
              const decode_env &env)
{
    if (d && d->has(key)) {
        ast::obj_t v = env.resolve(d->at(key));
        if (ast::is< int >(v))
            return ast::as< int >(v);
    }
    return def;
}

bool param_bool(const ast::dict_t *d, const char *key, bool def,
                const decode_env &env)
{
    if (d && d->has(key)) {
        ast::obj_t v = env.resolve(d->at(key));
        if (ast::is< bool >(v))
            return ast::as< bool >(v);
    }
    return def;
}

bool name_is(const ast::name_t &n, const char *full, const char *abbr)
{
    return n == full || n == abbr;
}

// A staged push: holds a constructed filter and applies it to the stream.
using pusher_t = std::function< void(boost::iostreams::filtering_istream &) >;

} // namespace

bool push_filters(boost::iostreams::filtering_istream &s,
                  const ast::dict_t &dict, const decode_env &env)
{
    namespace io = boost::iostreams;

    // /Filter (or its inline-image abbreviation /F) -> a list of names.
    ast::obj_t fobj;
    if (dict.has("/Filter"))
        fobj = env.resolve(dict.at("/Filter"));
    else if (dict.has("/F"))
        fobj = env.resolve(dict.at("/F"));
    else
        return true; // no filter: nothing to push

    std::vector< ast::name_t > names;
    if (ast::is< ast::name_t >(fobj)) {
        names.push_back(ast::as< ast::name_t >(fobj));
    } else if (ast::is< ast::array_t >(fobj)) {
        for (const auto &e : ast::as< ast::array_t >(fobj)) {
            ast::obj_t r = env.resolve(e);
            if (!ast::is< ast::name_t >(r))
                return false;
            names.push_back(ast::as< ast::name_t >(r));
        }
    } else {
        return false;
    }

    // /DecodeParms (or /DP), parallel to /Filter; pad with nulls.
    ast::obj_t pobj;
    if (dict.has("/DecodeParms"))
        pobj = env.resolve(dict.at("/DecodeParms"));
    else if (dict.has("/DP"))
        pobj = env.resolve(dict.at("/DP"));

    std::vector< ast::obj_t > parms;
    if (ast::is< ast::array_t >(pobj))
        for (const auto &e : ast::as< ast::array_t >(pobj))
            parms.push_back(env.resolve(e));
    else
        parms.push_back(pobj);
    parms.resize(names.size());

    // Collect decode-order push actions; a predictor follows its base codec.
    std::vector< pusher_t > pushers;

    auto params_of = [&](size_t i) -> const ast::dict_t * {
        return ast::is< ast::dict_t >(parms[i]) ? &ast::as< ast::dict_t >(parms[i])
                                                : nullptr;
    };

    auto add_predictor = [&](const ast::dict_t *pd) {
        int pred = param_int(pd, "/Predictor", 1, env);
        if (pred == 1)
            return;
        int cols = param_int(pd, "/Columns", 1, env);
        int clrs = param_int(pd, "/Colors", 1, env);
        int bpc  = param_int(pd, "/BitsPerComponent", 8, env);
        if (pred == 2)
            pushers.push_back([=](io::filtering_istream &s) {
                s.push(iostreams::tiff_predictor_input_filter_t(cols, clrs, bpc));
            });
        else
            pushers.push_back([=](io::filtering_istream &s) {
                s.push(iostreams::png_predictor_input_filter_t(cols, clrs, bpc));
            });
    };

    for (size_t i = 0; i < names.size(); ++i) {
        const ast::name_t &n  = names[i];
        const ast::dict_t *pd = params_of(i);

        if (name_is(n, "/ASCIIHexDecode", "/AHx")) {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(iostreams::asciihex_input_filter_t());
            });
        } else if (name_is(n, "/ASCII85Decode", "/A85")) {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(iostreams::ascii85_input_filter_t());
            });
        } else if (name_is(n, "/RunLengthDecode", "/RL")) {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(iostreams::runlength_input_filter_t());
            });
        } else if (name_is(n, "/FlateDecode", "/Fl")) {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(io::zlib_decompressor());
            });
            add_predictor(pd);
        } else if (name_is(n, "/LZWDecode", "/LZW")) {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(iostreams::lzw_input_filter_t());
            });
            add_predictor(pd);
        } else if (name_is(n, "/CCITTFaxDecode", "/CCF")) {
            cf_params_t p{};
            p.k                  = param_int(pd, "/K", 0, env);
            p.end_of_line        = param_bool(pd, "/EndOfLine", false, env);
            p.encoded_byte_align = param_bool(pd, "/EncodedByteAlign", false, env);
            p.columns            = param_int(pd, "/Columns", 1728, env);
            p.rows               = param_int(pd, "/Rows", 0, env);
            p.end_of_block       = param_bool(pd, "/EndOfBlock", true, env);
            p.black_is_1         = param_bool(pd, "/BlackIs1", false, env);
            if (p.rows < 1) {
                p.rows = param_int(&dict, "/Height", 0, env);
                if (p.rows < 1)
                    p.rows = param_int(&dict, "/H", 0, env);
            }
            pushers.push_back([p](io::filtering_istream &s) {
                s.push(iostreams::ccittfax_input_filter_t(p));
            });
        } else if (name_is(n, "/DCTDecode", "/DCT")) {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(iostreams::dct_input_filter_t());
            });
        } else if (n == "/JBIG2Decode") {
            std::vector< unsigned char > globals;
            if (pd && pd->has("/JBIG2Globals")) {
                std::string g = env.stream_bytes(pd->at("/JBIG2Globals"));
                globals.assign(g.begin(), g.end());
            }
            pushers.push_back([globals](io::filtering_istream &s) {
                s.push(iostreams::jbig2_input_filter_t(globals));
            });
        } else if (n == "/JPXDecode") {
            pushers.push_back([](io::filtering_istream &s) {
                s.push(iostreams::jpx_input_filter_t());
            });
        } else {
            return false; // unknown filter
        }
    }

    for (auto it = pushers.rbegin(); it != pushers.rend(); ++it)
        (*it)(s);
    return true;
}

std::unique_ptr< boost::iostreams::filtering_istream >
make_filtering_istream(const ast::dict_t &dict, const ast::stream_t &stream,
                       const decode_env &env)
{
    namespace io = boost::iostreams;

    auto ptr = std::make_unique< io::filtering_istream >();
    if (!push_filters(*ptr, dict, env))
        return nullptr;

    ptr->push(io::array_source(stream.data(), stream.size()));
    return ptr;
}

std::optional< std::string >
decode(const ast::dict_t &dict, const std::string &raw, const decode_env &env)
{
    namespace io = boost::iostreams;

    io::filtering_istream s;
    if (!push_filters(s, dict, env))
        return std::nullopt;

    try {
        s.push(io::array_source(raw.data(), raw.size()));
        std::string out{ std::istreambuf_iterator< char >(s),
                         std::istreambuf_iterator< char >() };
        if (s.bad())
            return std::nullopt;
        return out;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

} // namespace ypdf::stream
