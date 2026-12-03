// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_CANONICAL_DUMP_HH
#define YPDF_CANONICAL_DUMP_HH

// Render a ypdf object in xpdf pdfobjdump's canonical text form, for the
// cross-parser oracle: dict keys sorted, %.12g reals, "N G R" refs, FNV stream
// hash, strings decoded to canonical uppercase hex.  Shared by the linear-sweep
// and xref-driven dumpers.

#include <ypdf/parser.hh>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

namespace ypdf::dump {

namespace ast = ypdf::parser::ast;

inline uint64_t fnv1a(const char *p, size_t n)
{
    uint64_t h = 1469598103934665603ULL; // matches pdfobjdump
    for (size_t i = 0; i < n; ++i) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// Decode a raw PDF string lexeme -- literal "(...)" or hex "<...>" -- to its
// bytes, re-emit as uppercase hex, matching pdfobjdump.
inline std::string string_to_hex(const ast::string_t &s)
{
    const std::string bytes = ast::decode_string(s);

    static const char *H = "0123456789ABCDEF";
    std::string        out = "<";
    out.reserve(bytes.size() * 2 + 2);
    for (unsigned char b : bytes) {
        out += H[b >> 4];
        out += H[b & 0xf];
    }
    out += ">";
    return out;
}

inline std::string render(const ast::obj_t &);

struct render_visitor : boost::static_visitor< std::string >
{
    render_visitor() {} // static_visitor's default ctor is protected

    std::string operator()(const ast::null_t &) const { return "null"; }
    std::string operator()(bool b) const { return b ? "true" : "false"; }

    std::string operator()(int i) const
    {
        char b[32];
        std::snprintf(b, sizeof b, "%d", i);
        return b;
    }
    std::string operator()(double d) const
    {
        char b[32];
        std::snprintf(b, sizeof b, "%.12g", d);
        return b;
    }
    std::string operator()(const ast::ref_t &r) const
    {
        char b[48];
        std::snprintf(b, sizeof b, "%d %d R", r.num, r.gen);
        return b;
    }
    std::string operator()(const ast::name_t &n) const { return n; }
    std::string operator()(const ast::string_t &s) const { return string_to_hex(s); }

    std::string operator()(const ast::array_t &a) const
    {
        std::string out = "[";
        for (const auto &e : a) {
            out += ' ';
            out += render(e);
        }
        out += " ]";
        return out;
    }
    std::string operator()(const ast::dict_t &d) const
    {
        std::vector< std::string > entries;
        for (const auto &kv : d)
            entries.push_back(std::string(std::get< 0 >(kv)) + " " +
                              render(std::get< 1 >(kv)));
        std::sort(entries.begin(), entries.end());
        std::string out = "<<";
        for (const auto &e : entries) {
            out += ' ';
            out += e;
        }
        out += " >>";
        return out;
    }
    std::string operator()(const ast::stream_t &s) const
    {
        char b[80];
        std::snprintf(b, sizeof b, "stream %zu fnv1a:%016llx\nendstream",
                      s.size(), (unsigned long long)fnv1a(s.data(), s.size()));
        return b;
    }
};

inline std::string render(const ast::obj_t &o)
{
    return boost::apply_visitor(render_visitor{}, o);
}

// Render the body of an indirect object: a dict + stream pair as
// "<<dict>>\nstream..\nendstream", a lone value as the value itself.  Anything
// else (a malformed/lenient multi-object body) falls back to the raw scanned
// sequence rendered as an array literal.
inline std::string render_body(const ast::sequence_t &body)
{
    if (body.size() == 2 && ast::is< ast::dict_t >(body[0]) &&
        ast::is< ast::stream_t >(body[1]))
        return render(body[0]) + "\n" + render(body[1]);
    if (body.size() == 1)
        return render(body[0]);
    return render(ast::obj_t(ast::array_t(body.begin(), body.end())));
}

} // namespace ypdf::dump

#endif // YPDF_CANONICAL_DUMP_HH
