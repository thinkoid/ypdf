// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/detail/defs.hh>
#include <ypdf/parser.hh>

#include <iterator>
#include <set>
#include <vector>

namespace ypdf {
namespace detail {

//
// Render a committed-failure diagnostic.  The driver layer is the only place
// that reports: a failure here is fatal (no backtracking).  Prefer the furthest
// leaf failure recorded in err -- it points at where the parse actually broke,
// not at the start of the committed unit -- falling back to the unit boundary
// when nothing was recorded.
//
template< typename Iterator >
void report(Iterator first, Iterator start, Iterator iter, Iterator last,
            const parser::error_ctx_t &err, const char *fallback)
{
    Iterator    at   = iter;
    const char *what = fallback;

    if (err.offset >= 0) {
        at = std::next(first, err.offset);
        if (err.expected)
            what = err.expected;
    }

    parser::expected(first, start, at, last, what);
}

} // namespace detail

template< typename Iterator >
bool parse(Iterator first, Iterator &iter, Iterator last,
           std::vector< parser::ast::xref_t > &attr,
           parser::ast::dict_t &trailer)
{
    using namespace parser;

    auto        start = iter;
    off_t       off;
    error_ctx_t err;

    if (!rstartxref(first, iter, last, off, err)) {
        ypdf::detail::report(first, start, iter, last, err, "startxref");
        return false;
    }

    // A malformed startxref offset must not seek past the buffer.
    if (off < 0 || off > std::distance(first, last)) {
        expected(first, start, iter, last, "startxref offset in range");
        return false;
    }

    iter = first;
    std::advance(iter, off);

    std::vector< ast::xref_t > table;
    std::set< std::ptrdiff_t > seen;

    for (auto start = iter; iter != last; start = iter) {
        // A cyclic /Prev chain (section A -> B -> A) would otherwise loop
        // forever: stop once we revisit a section we have already parsed.
        if (!seen.insert(std::distance(first, iter)).second)
            break;

        std::vector< ast::xref_t > section;
        ast::dict_t                trailer_;

        if (!xrefs_section(first, iter, last, section, trailer_, err))
            return ypdf::detail::report(first, start, iter, last, err, "xref section"),
                   false;

        table.insert(table.end(), section.begin(), section.end());

        // A hybrid-reference file: a classic trailer's /XRefStm names an xref
        // stream carrying the entries this section hides from pre-1.5 readers
        // (the ObjStm residents).  Parse that one section as a side trip --
        // appended after the classic entries, so the classic section wins the
        // newest-first collapse -- and drop its dictionary and its /Prev: the
        // classic chain drives the trailer and the walk (stock behavior).
        if (ast::has(trailer_, "/XRefStm") &&
            ast::is< int >(ast::at(trailer_, "/XRefStm"))) {
            // Bounds-check in off_t, as with /Prev: a negative or out-of-range
            // offset must not move the iterator outside [first, last) (UB) --
            // the key is simply ignored.  The seen set already covers the side
            // trip: a revisited offset is skipped, not re-parsed.
            const off_t off = as< int >(ast::at(trailer_, "/XRefStm"));

            if (0 <= off && off < std::distance(first, last) &&
                seen.insert(off).second) {
                auto side = first;
                std::advance(side, off);

                std::vector< ast::xref_t > entries;
                ast::dict_t ignore;

                if (!xrefs_section(first, side, last, entries, ignore, err)) {
                    ypdf::detail::report(first, start, side, last, err,
                                         "hybrid xref stream");
                    return false;
                }

                table.insert(table.end(), entries.begin(), entries.end());
            }
        }

        // The chain is walked newest-first: the first trailer seen is the
        // document's (newest wins, as with the xref entries).
        if (trailer.empty())
            trailer = std::move(trailer_);
    }

    return attr = std::move(table), true;
}

template< typename Iterator >
bool parse(Iterator first, Iterator &iter, Iterator last,
           std::vector< parser::ast::xref_t > &attr)
{
    parser::ast::dict_t ignore;
    return parse(first, iter, last, attr, ignore);
}

template< typename Iterator >
bool parse(Iterator first, Iterator &iter, Iterator last,
           std::vector< parser::ast::iobj_t > &attr,
           std::vector< parser::ast::dict_t > &trailers)
{
    using namespace ypdf::parser;

    std::vector< ast::iobj_t > xs;
    std::vector< ast::dict_t > ts;
    error_ctx_t                err;

    for (SKIP; iter != last; SKIP) {
        const auto start = iter;

        switch (*iter) {
        case '%':
            if (!comment(first, iter, last))
                return false;

            break;

        case 's': {
            //
            // startxref
            //
            off_t ignore;

            if (!startxref(first, iter, last, ignore, err)) {
                ypdf::detail::report(first, start, iter, last, err, "startxref");
                return false;
            }
        } break;

        case 't': {
            //
            // trailer
            //
            ast::dict_t trailer_;

            if (!trailer(first, iter, last, trailer_, err)) {
                ypdf::detail::report(first, start, iter, last, err, "trailer");
                return false;
            }

            // Kept in sweep order (oldest first): the caller decides which one
            // speaks for the document.
            ts.emplace_back(std::move(trailer_));
        } break;

        case 'x': {
            //
            // xref
            //
            std::vector< ast::xref_t > ignore;

            if (!xrefs(first, iter, last, ignore, err)) {
                ypdf::detail::report(first, start, iter, last, err, "xref");
                return false;
            }
        } break;

        default:
            if (std::isdigit((unsigned char)*iter)) {
                ast::iobj_t iobj_;

                if (!iobj(first, iter, last, iobj_, err)) {
                    ypdf::detail::report(first, start, iter, last, err, "object");
                    return false;
                }

                xs.emplace_back(std::move(iobj_));
            } else {
                expected(first, start, iter, last, "anything but this");
                return false;
            }
            break;
        }
    }

    return std::swap(xs, attr), std::swap(ts, trailers), true;
}

template< typename Iterator >
bool parse(Iterator first, Iterator &iter, Iterator last,
           std::vector< parser::ast::iobj_t > &attr)
{
    std::vector< parser::ast::dict_t > ignore;
    return parse(first, iter, last, attr, ignore);
}

} // namespace ypdf
