// -*- mode: c++; -*-

#include <ypdf/ypdf.hh>

#include "ypdf/parser/ast/xref.hh"
namespace ast = ypdf::parser::ast;

#include <ypdf/model/doc.hh>
#include <ypdf/stream/decode.hh>

#include "io.hh"
#include "options.hh"

#include <iostream>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/stream.hpp>
#include <boost/iostreams/filtering_stream.hpp>
#include <boost/iostreams/device/mapped_file.hpp>
namespace io = ::boost::iostreams;

#include <range/v3/view/filter.hpp>
using namespace ranges;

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

namespace example {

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

} // namespace example

static auto
make_filtering_istream(const options_t &opts, const ast::dict_t &dict)
{
    auto ptr = std::make_unique< io::filtering_istream >();

    // Build the stream's filter chain through the shared dispatcher so the
    // example honours exactly the filters (and /DecodeParms) the library does.
    if (opts.have("deflate") && dict.has("/Filter")) {
        const auto chain = ypdf::stream::filter_chain(dict);
        if (!chain || !ypdf::stream::push_filters(*ptr, *chain))
            throw std::runtime_error("unsupported filter");
    }

    return ptr;
}

static auto
make_filtering_ostream(const options_t &opts)
{
    auto ptr = std::make_unique< io::filtering_ostream >();

    if (opts.have("hex"))
        ptr->push(example::asciihex_output_filter_t());

    ptr->push(boost::ref(std::cout));

    return ptr;
}

////////////////////////////////////////////////////////////////////////

template< typename Xs >
inline void do_run_with(const options_t &opts, Xs &&xs)
{
    auto out = make_filtering_ostream(opts);

    for (const auto &x : xs) {
        std::cout << x.xref;

        const auto &body = x.body;
        ASSERT(body.size());

        const auto &dict = as< ast::dict_t >(body[0]);
        std::cout << dict << std::endl;

        if (1 < body.size()) {
            auto in = make_filtering_istream(opts, dict);

            const auto &stream = as< ast::stream_t >(body[1]);
            in->push(io::array_source(stream.data(), stream.size()));

            for (int c; EOF != (c = in->get()); ) {
                ASSERT(0 <= c && c <= 256);
                out->put(char(c));
            }

            out->flush();
        }

        std::cout << std::endl;
    }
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

auto by_ref = [](int arg) {
    return [=](const ast::xref_t &xref) { return xref.ref().num == arg; };
};

auto by_type = [](std::string arg) {
    return [type = std::move(arg)](const ast::iobj_t &iobj) {
        const ast::dict_t *p = dict_of(iobj);            
        return p && p->has("/Type") && ast::as< ast::name_t >(p->at("/Type")) == type;
    };
};

static void run_with(const options_t &opts)
{
    // The doc borrows the mapped bytes: src must outlive it.
    io::mapped_file_source src(opts["input"].as< std::string >());

    auto opt = ypdf::model::load(src.data(), src.data() + src.size());
    if (!opt)
        throw std::runtime_error("xrefs parsing failed");
    auto &doc = *opt;

    auto xs = doc.xrefs | views::filter(
        [](const auto &arg) { return !ast::is< ast::free_xref_t >(arg); });

    auto resolve = [&doc](const ast::xref_t &xref) -> const ast::iobj_t & {
        return ypdf::model::fetch(doc, xref);
    };

    if (opts.have("ref")) {
        auto xs0 = xs
            | views::filter(by_ref(opts["ref"].as< int >()))
            | views::transform(resolve);
        
        if (opts.have("type")) {
            do_run_with(opts, xs0 | views::filter(by_type(opts["type"].as< std::string >())));
        } else {
            do_run_with(opts, xs0);
        }
    } else if (opts.have("type")) {
        do_run_with(opts, xs
            | views::transform(resolve)
            | views::filter(by_type(opts["type"].as< std::string >())));
    } else {
        do_run_with(opts, xs | views::transform(resolve));
    }    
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
