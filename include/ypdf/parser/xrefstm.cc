// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/xrefstm.hh>

#include <ypdf/parser/ast/name.hh>
#include <ypdf/parser/ast/iobj.hh>
#include <ypdf/parser/ast/obj.hh>

#include <ypdf/stream.hh>

#include <exception>

#include <range/v3/algorithm/copy.hpp>
#include <range/v3/iterator/insert_iterators.hpp>
#include <range/v3/range/conversion.hpp>
#include <range/v3/view/chunk.hpp>
#include <range/v3/view/transform.hpp>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/stream.hpp>
#include <boost/iostreams/filter/zlib.hpp>
#include <boost/iostreams/filtering_stream.hpp>

namespace ypdf::parser {
namespace detail {

// Raised for malformed xref-stream data (widths, shapes, counts, entry types).
// Carries a static label and is caught at the xrefstm() boundary, where it is
// turned into an ordinary parse failure -- so document-controlled data never
// trips an assertion or lets an exception escape the parser.
struct bad_xref_stream
{
    const char *what;
};

template< typename Rng, size_t... I >
auto to_tuple_fn(Rng &&rng, std::index_sequence< I... >)
{
    return std::make_tuple(rng[I]...);
}

template< typename T, size_t N > struct homogenous_tuple_t
{
    template< typename = std::make_index_sequence< N > > struct impl;

    template< size_t... Is > struct impl< std::index_sequence< Is... > >
    {
        template< size_t > using wrap = T;
        using type = std::tuple< wrap< Is >... >;
    };

public:
    using type = typename impl<>::type;
};

template< typename T, size_t N > inline auto to_tuple_array(const ast::obj_t &obj)
{
    using namespace ranges;

    using tuple_type = typename homogenous_tuple_t< T, N >::type;
    using result_type = std::vector< tuple_type >;

    auto to_type = [](const auto &x) { return ast::as< T >(x); };

    auto to_tuple = [](const auto &rng) -> tuple_type {
        return to_tuple_fn(rng, std::make_index_sequence< N >{});
    };

    const auto rng = as< ast::array_t >(obj) | views::transform(to_type) |
                     views::chunk(N) | views::transform(to_tuple);

    return rng | to< result_type >();
}

template< typename T > inline auto to_array(const ast::obj_t &obj)
{
    using namespace ranges;

    std::vector< T > xs;

    if (is< ast::array_t >(obj)) {
        copy(as< ast::array_t >(obj) |
                 views::transform([](const auto &x) { return ast::as< T >(x); }),
             ranges::back_inserter(xs));
    } else if (ast::is< T >(obj)) {
        xs.push_back(ast::as< T >(obj));
    } else {
        throw bad_xref_stream{ "xref stream /Filter has unexpected shape" };
    }

    return xs;
};

inline auto make_filtering_istream(const ast::dict_t &dict)
{
    using namespace ranges;
    namespace io = ::boost::iostreams;

    auto ptr = std::make_unique< io::filtering_istream >();

    if (dict.has("/Filter")) {
        for (const auto &filter : to_array< ast::name_t >(dict.at("/Filter"))) {
            if (filter == "/FlateDecode") {
                ptr->push(io::zlib_decompressor());
            } else if (filter == "/ASCII85Decode") {
                ptr->push(iostreams::ascii85_input_filter_t());
            } else if (filter == "/LZWDecode") {
                ptr->push(iostreams::lzw_input_filter_t());
            } else if (filter == "/DCTDecode") {
                ptr->push(iostreams::dct_input_filter_t());
            } else {
                throw bad_xref_stream{ "unsupported xref-stream filter" };
            }
        }
    }

    return ptr;
}

inline auto xrefstm_W(const ast::dict_t &dict) -> std::tuple< int, int, int >
{
    // /W is required: exactly three non-negative field widths.
    if (!dict.has("/W") || !ast::is< ast::array_t >(dict.at("/W")))
        throw bad_xref_stream{ "xref stream /W must be an array" };

    const auto &w = ast::as< ast::array_t >(dict.at("/W"));

    if (w.size() < 3)
        throw bad_xref_stream{ "xref stream /W needs three field widths" };

    const auto [a, b, c] = to_tuple_array< int, 3 >(dict.at("/W")).front();

    // Widths are signed in the AST; reject negatives (which would defeat the
    // countdown in xrefstm_get) and absurd widths (overflow on shift).
    if (a < 0 || b < 0 || c < 0 || a > 8 || b > 8 || c > 8)
        throw bad_xref_stream{ "xref stream /W field width out of range" };

    return { a, b, c };
}

inline auto xrefstm_Index(const ast::dict_t &dict, size_t default_size)
    -> std::vector< std::tuple< int, int > >
{
    if (!dict.has("/Index"))
        return { { 0, int(default_size) } };

    if (!ast::is< ast::array_t >(dict.at("/Index")) ||
        ast::as< ast::array_t >(dict.at("/Index")).size() % 2)
        throw bad_xref_stream{ "xref stream /Index must be an array of pairs" };

    auto index = to_tuple_array< int, 2 >(dict.at("/Index"));

    // Each subsection is (first-object-number, count); both must be >= 0.  A
    // negative count would make the entry loop run until signed overflow, and a
    // negative start would synthesise negative object numbers.
    for (const auto &[start, len] : index)
        if (start < 0 || len < 0)
            throw bad_xref_stream{ "xref stream /Index has a negative value" };

    return index;
}

inline long long xrefstm_get(::boost::iostreams::filtering_istream &stream,
                             int w)
{
    // Accumulate into 64 bits; w is already validated to [0, 8] so no shift
    // overflow, and the result is returned widened (offsets can exceed INT_MAX).
    unsigned long long n = 0;

    for (int c; w && EOF != (c = stream.get()); --w)
        n = (n << 8) | ((unsigned)c & 0xff);

    if (w)
        throw bad_xref_stream{ "truncated xref stream" };

    return (long long)n;
}

inline auto xrefstm_block(::boost::iostreams::filtering_istream &stream,
                          int start, int len, int a, int b, int c)
{
    // Field 2 (offset / object-stream number) is mandatory; without it an entry
    // carries no location.
    if (b <= 0)
        throw bad_xref_stream{ "xref stream needs a positive field-2 width" };

    std::vector< ast::xref_t > xrefs_;

    for (int i = start; len; ++i, --len) {
        long long x = 1, y = 0, z = 0;

        if (a)
            x = xrefstm_get(stream, a);

        switch (x) {
        case 0:
            y = xrefstm_get(stream, b);

            if (c)
                z = xrefstm_get(stream, c);

            xrefs_.emplace_back(ast::free_xref_t{ { i, int(z) } });
            break;

        case 1:
            y = xrefstm_get(stream, b);

            if (c)
                z = xrefstm_get(stream, c);

            xrefs_.emplace_back(ast::basic_xref_t{ { i, int(z) }, off_t(y) });
            break;

        case 2:
            y = xrefstm_get(stream, b);

            if (c)
                z = xrefstm_get(stream, c);

            xrefs_.emplace_back(
                ast::stream_xref_t{ { i, 0 }, { int(y), 0 }, size_t(z) });
            break;

        default:
            throw bad_xref_stream{ "unknown xref-stream entry type" };
        }
    }

    return xrefs_;
}

inline auto xrefstm_xrefs(const ast::dict_t &dict, const ast::stream_t &stream)
{
    std::vector< ast::xref_t > xrefs_;

    // /Type /XRef and a positive /Size are required by the spec; these are
    // properties of untrusted input, so reject rather than assert.
    if (!dict.has("/Type") || !ast::is< ast::name_t >(dict.at("/Type")) ||
        as< ast::name_t >(dict.at("/Type")) != "/XRef")
        throw bad_xref_stream{ "xref stream missing /Type /XRef" };

    if (!dict.has("/Size") || !ast::is< int >(dict.at("/Size")) ||
        as< int >(dict.at("/Size")) <= 0)
        throw bad_xref_stream{ "xref stream needs a positive /Size" };

    const int size = as< int >(dict.at("/Size"));

    const auto [a, b, c] = xrefstm_W(dict);
    const auto index = xrefstm_Index(dict, size);

    {
        namespace io = boost::iostreams;

        auto ptr = make_filtering_istream(dict);
        ptr->push(io::array_source(stream.data(), stream.size()));

        for (const auto& [start, len] : index) {
            const auto block = xrefstm_block(*ptr, start, len, a, b, c);
            xrefs_.insert(xrefs_.end(), block.begin(), block.end());
        }

        // The /W * /Index geometry must account for the whole decoded stream:
        // a surplus of trailing bytes means the declared shape disagrees with
        // the data.
        if (ptr->get() != EOF)
            throw bad_xref_stream{ "xref stream has trailing bytes" };
    }

    return xrefs_;
}

} // namespace detail

template< typename Iterator >
bool xrefstm(Iterator first, Iterator &iter, Iterator last,
             std::vector< ast::xref_t > &attr, error_ctx_t &err)
{
    ast::iobj_t iobj_;

    if (!iobj(first, iter, last, iobj_, err))
        return false;

    // An xref stream's body is a dictionary followed by its stream data.
    if (!ast::is< ast::array_t >(iobj_.obj) ||
        2 != ast::as< ast::array_t >(iobj_.obj).size() ||
        !ast::is< ast::dict_t >(iobj_.obj[0]) ||
        !ast::is< ast::stream_t >(iobj_.obj[1]))
        return fail(first, iter, err, "xref stream (dictionary + stream)");

    const auto &dict = as< ast::dict_t >(iobj_.obj[0]);
    const auto &stm = as< ast::stream_t >(iobj_.obj[1]);

    // Decode under one boundary: malformed shapes/widths/counts (bad_xref_stream)
    // and decompression/filter failures both become an ordinary parse failure
    // here, so neither an assertion nor an exception escapes the parser.
    try {
        attr = detail::xrefstm_xrefs(dict, stm);
    } catch (const detail::bad_xref_stream &e) {
        return fail(first, iter, err, e.what);
    } catch (const std::exception &) {
        return fail(first, iter, err, "xref stream (decode failed)");
    }

    // The xref stream is itself an indirect object but does not list its own
    // entry; add it so the object can be resolved like any other.
    attr.push_back(iobj_.xref);

    iter = last; // default: no more sections

    if (dict.has("/Prev") && ast::is< int >(dict.at("/Prev"))) {
        // Seek in off_t and bounds-check first: a negative or out-of-range
        // /Prev must not move the iterator outside [first, last] (UB).  An
        // out-of-range /Prev simply ends the chain.
        const off_t off = as< int >(dict.at("/Prev"));

        if (0 <= off && off <= std::distance(first, last))
            std::advance((iter = first), off);
    }

    return true;
}

} // ypdf::parser
