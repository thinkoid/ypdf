// -*- mode: c++ -*-
// Copyright 2026 Thinkoid, LLC

//
// ypdf-dump: emit parsed objects in xpdf pdfobjdump's canonical form, for the
// cross-parser oracle (diff ypdf vs xpdf pdfobjdump on a shared corpus).
//
//   N gen obj <value> endobj
//
// with dict keys sorted, reals as %.12g, refs as "N G R", and streams as
// "stream <len> fnv1a:<hash>\nendstream".  Uses the linear iobj sweep (no xref).
//

#include <ypdf/parser.hh>

#include <boost/iostreams/device/mapped_file.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

namespace ast = ypdf::parser::ast;
namespace io  = boost::iostreams;

static uint64_t fnv1a(const char *p, size_t n)
{
    uint64_t h = 1469598103934665603ULL; // matches pdfobjdump
    for (size_t i = 0; i < n; ++i) {
        h ^= (unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int hexval(unsigned char c)
{
    if ('0' <= c && c <= '9') return c - '0';
    if ('a' <= c && c <= 'f') return c - 'a' + 10;
    if ('A' <= c && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decode a raw PDF string lexeme -- literal "(...)" (escapes/octal) or hex
// "<...>" -- to its bytes, then re-emit as uppercase hex <..>, matching how
// pdfobjdump canonicalizes strings.  ypdf stores strings undecoded, so the
// decode lives here.
static std::string string_to_hex(const std::string &s)
{
    std::string bytes;

    if (!s.empty() && s.front() == '<') {
        int hi = -1;
        for (size_t i = 1; i < s.size() && s[i] != '>'; ++i) {
            int v = hexval((unsigned char)s[i]);
            if (v < 0)
                continue;
            if (hi < 0)
                hi = v;
            else {
                bytes.push_back((char)((hi << 4) | v));
                hi = -1;
            }
        }
        if (hi >= 0)
            bytes.push_back((char)(hi << 4)); // odd trailing digit -> pad low nibble
    } else {
        // literal "( ... )": skip the delimiters, decode escapes
        for (size_t i = 1; i + 1 < s.size();) {
            char c = s[i];
            if (c != '\\') {
                bytes.push_back(c);
                ++i;
                continue;
            }
            if (++i + 1 >= s.size())
                break; // backslash just before ')'
            char e = s[i];
            switch (e) {
            case 'n': bytes.push_back('\n'); ++i; break;
            case 'r': bytes.push_back('\r'); ++i; break;
            case 't': bytes.push_back('\t'); ++i; break;
            case 'b': bytes.push_back('\b'); ++i; break;
            case 'f': bytes.push_back('\f'); ++i; break;
            case '(': bytes.push_back('(');  ++i; break;
            case ')': bytes.push_back(')');  ++i; break;
            case '\\': bytes.push_back('\\'); ++i; break;
            case '\r': ++i; if (i + 1 < s.size() && s[i] == '\n') ++i; break; // line cont.
            case '\n': ++i; break;                                            // line cont.
            default:
                if ('0' <= e && e <= '7') {
                    int v = e - '0';
                    ++i;
                    for (int k = 0; k < 2 && i + 1 < s.size() && '0' <= s[i] &&
                                    s[i] <= '7';
                         ++k, ++i)
                        v = v * 8 + (s[i] - '0');
                    bytes.push_back((char)(v & 0xff));
                } else {
                    bytes.push_back(e); // unknown escape: drop '\', keep char
                    ++i;
                }
            }
        }
    }

    static const char *H = "0123456789ABCDEF";
    std::string        out = "<";
    for (unsigned char b : bytes) {
        out += H[b >> 4];
        out += H[b & 0xf];
    }
    out += ">";
    return out;
}

static std::string render(const ast::obj_t &);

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
    std::string operator()(const ast::string_t &s) const
    {
        return string_to_hex(s);
    }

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
        std::sort(entries.begin(), entries.end()); // pdfobjdump sorts keys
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

static std::string render(const ast::obj_t &o)
{
    return boost::apply_visitor(render_visitor{}, o);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: dump <file.pdf>\n");
        return 2;
    }

    try {
        io::mapped_file_source src(argv[1]);

        const char *first = src.data();
        const char *iter  = first;
        const char *last  = first + src.size();

        std::vector< ast::iobj_t > objs;
        if (!ypdf::parse(first, iter, last, objs))
            return 1; // partial/failed parse -- nothing to compare

        // Emit in object-number order, matching pdfobjdump's xref-driven order.
        std::vector< std::tuple< int, int, std::string > > lines;
        for (const auto &iobj : objs) {
            const auto &ref  = iobj.xref.ref();
            const auto &body = ast::as< ast::array_t >(iobj.obj); // always wrapped

            std::string text;
            // dict + stream -> "<<dict>>\nstream...\nendstream", matching
            // pdfobjdump; a lone value -> the value; anything else -> the array.
            if (body.size() == 2 && ast::is< ast::dict_t >(body[0]) &&
                ast::is< ast::stream_t >(body[1]))
                text = render(body[0]) + "\n" + render(body[1]);
            else if (body.size() == 1)
                text = render(body[0]);
            else
                text = render(iobj.obj);

            lines.emplace_back(ref.num, ref.gen, std::move(text));
        }

        std::sort(lines.begin(), lines.end(),
                  [](const auto &a, const auto &b) {
                      if (std::get< 0 >(a) != std::get< 0 >(b))
                          return std::get< 0 >(a) < std::get< 0 >(b);
                      return std::get< 1 >(a) < std::get< 1 >(b);
                  });

        for (const auto &l : lines)
            std::printf("%d %d obj %s endobj\n", std::get< 0 >(l),
                        std::get< 1 >(l), std::get< 2 >(l).c_str());
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "dump: %s\n", e.what());
        return 2;
    }
}
