// -*- mode: c++; -*-

#include <ypdf/ypdf.hh>

#include <ypdf/model/doc.hh>
#include <ypdf/stream/decode.hh>

#include "io.hh"
#include "options.hh"

#include <iostream>
#include <memory>
#include <optional>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/filtering_stream.hpp>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/device/mapped_file.hpp>
namespace io = ::boost::iostreams;

#include <range/v3/view/filter.hpp>
#include <range/v3/view/transform.hpp>
using namespace ranges;

namespace ast = ypdf::parser::ast;

////////////////////////////////////////////////////////////////////////

options_t::options_t(int argc, char **argv)
{
    {
        auto tmp = std::make_pair(
            "program", ::po::variable_value(std::string(argv[0]), false));
        map_.insert(tmp);
    }

    ::po::options_description generic("Generic options");
    ::po::options_description config("Configuration options");

    generic.add_options()("version,v", "version")("help,h", "this");

    config.add_options()
        ( "hex", "write binary data as ASCII hex")
        ( "deflate", "deflate compressed streams")
        ( "trailer", "print the trailer dictionary and exit")
        ( "type,t", ::po::value< std::string >(), "filter objects by type")
        ( "ref,r",  ::po::value< int >(), "filter objects by ref number")
        ("input,i", ::po::value< std::string >(), "input (file).");

    desc_ = std::make_shared< ::po::options_description >();

    desc_->add(generic);
    desc_->add(config);

    store(::po::command_line_parser(argc, argv).options(*desc_).run(), map_);

    ::po::positional_options_description pos;
    pos.add("input", -1);

    store(::po::command_line_parser(argc, argv).
          options(*desc_).positional(pos).run(), map_);

    notify(map_);
}

////////////////////////////////////////////////////////////////////////

namespace {

struct asciihex_output_filter_t : public boost::iostreams::output_filter
{
    template< typename Sink >
    bool put(Sink &dst, char c)
    {
        static const char *s = "0123456789ABCDEF";

        if (eof_)
            return false;

        const auto u = static_cast< unsigned char >(c);

        return
            ::io::put(dst, s[(u & 0xF0) >> 4]) &&
            ::io::put(dst, s[ u & 0x0F]) &&
            ::io::put(dst, ' ');
    }

    template< typename Sink >
    void close(Sink &dst)
    {
        eof_ = true;
    }

private:
    bool eof_ = false;
};

}

static auto
make_identity_istream(const ast::stream_t &stream)
{
    auto ptr = std::make_unique< io::filtering_istream >();
    ptr->push(io::array_source(stream.data(), stream.size()));

    return ptr;
}

static auto
make_decoding_istream(ypdf::model::doc_t &doc, const ast::dict_t &dict,
                      const ast::stream_t &stream)
{
    auto ptr = ypdf::stream::make_filtering_istream(
        dict, stream.data(), stream.size(),
        [&doc](const ast::ref_t &r) { return &ypdf::model::fetch(doc, r); });

    if (!ptr)
        throw std::runtime_error("unsupported filter");

    return ptr;
}

static auto
make_filtering_ostream(const options_t &opts)
{
    auto ptr = std::make_unique< io::filtering_ostream >();

    if (opts.have("hex"))
        ptr->push(asciihex_output_filter_t());

    ptr->push(boost::ref(std::cout));

    return ptr;
}

////////////////////////////////////////////////////////////////////////

static void
print(const options_t &opts, ypdf::model::doc_t &doc,
      io::filtering_ostream &out, const ast::iobj_t &x)
{
    std::cout << x.xref;

    const auto &body = x.body;
    ASSERT(body.size());

    if (!ast::is< ast::dict_t >(body[0])) {
        // A plain value body (array, number, ...) -- no stream can follow.
        std::cout << body[0] << std::endl << std::endl;
        return;
    }

    const auto &dict = as< ast::dict_t >(body[0]);
    std::cout << dict << std::endl;

    if (1 < body.size()) {
        const auto &stream = as< ast::stream_t >(body[1]);

        auto in = opts.have("deflate")
            ? make_decoding_istream(doc, dict, stream)
            : make_identity_istream(stream);

        for (int c; EOF != (c = in->get()); ) {
            ASSERT(0 <= c && c <= 256);
            out.put(char(c));
        }

        out.flush();
    }

    std::cout << std::endl;
}

static const ast::dict_t *
dict_of(const ast::iobj_t &iobj)
{
    // A plain object's body is its single value; a stream's is dict + stream.
    // Either way the dict, when present, is body[0] -- but a one-element body
    // may hold any value (int, array, ...), so guard the type before casting.
    if (!iobj.body.empty() && ast::is< ast::dict_t >(iobj.body[0]))
        return &as< ast::dict_t >(iobj.body[0]);

    return nullptr;
}

// The option-driven predicates match everything when their option is absent,
// so run_with composes one pipeline instead of dispatching per combination.
static auto by_ref(const options_t &opts)
{
    std::optional< int > num;
    if (opts.have("ref"))
        num = opts["ref"].as< int >();

    return [num](const ast::xref_t &xref) {
        return !num || xref.ref().num == *num;
    };
}

static auto by_type(const options_t &opts)
{
    std::optional< std::string > type;
    if (opts.have("type"))
        type = opts["type"].as< std::string >();

    return [type = std::move(type)](const ast::iobj_t &iobj) {
        if (!type)
            return true;

        const ast::dict_t *p = dict_of(iobj);
        return p && ast::has(*p, "/Type") &&
               ast::as< ast::name_t >(ast::at(*p, "/Type")) == *type;
    };
}

static void run_with(const options_t &opts)
{
    // The doc borrows the mapped bytes: src must outlive it.
    io::mapped_file_source src(opts["input"].as< std::string >());

    auto opt = ypdf::model::load(src.data(), src.data() + src.size());
    if (!opt)
        throw std::runtime_error("xrefs parsing failed");
    auto &doc = *opt;

    if (opts.have("trailer")) {
        std::cout << doc.trailer << std::endl;
        return;
    }

    const auto in_use = [](const ast::xref_t &xref) {
        return !ast::is< ast::free_xref_t >(xref);
    };

    const auto resolve = [&doc](const ast::xref_t &xref) -> const ast::iobj_t & {
        return ypdf::model::fetch(doc, xref);
    };

    auto out = make_filtering_ostream(opts);

    auto xs = doc.xrefs
        | views::filter(in_use)
        | views::filter(by_ref(opts))
        | views::transform(resolve)
        | views::filter(by_type(opts));

    for (const auto &x : xs)
        print(opts, doc, *out, x);
}

static void program_options_from(int &argc, char **argv)
{
    bool complete_invocation = false;

    options_t program_options(argc, argv);

    if (program_options.have("version")) {
        std::cout << "ypdf v0.1\n";
        complete_invocation = true;
    }

    if (program_options.have("help")) {
        std::cout << program_options.description() << std::endl;
        complete_invocation = true;
    }

    if (complete_invocation)
        exit(0);

    global_options(program_options);
}

int main(int argc, char **argv)
{
    program_options_from(argc, argv);

    try {
        run_with(global_options());
    } catch (const std::exception &x) {
        std::cerr << x.what() << std::endl;
        return 1;
    }

    return 0;
}
