// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/lit.hh>
#include <ypdf/parser/error.hh>
#include <ypdf/parser/numeric.hh>
#include <ypdf/parser/skip.hh>

#include <limits>
#include <string>

namespace ypdf::parser {

template< typename Iterator >
bool bool_(Iterator first, Iterator &iter, Iterator last, bool &b,
           error_ctx_t &err)
{
    if (iter != last) {
        switch (*iter) {
        case 't':
            if (keyword(first, iter, last, "true"))
                return b = true;
            break;

        case 'f':
            if (keyword(first, iter, last, "false"))
                return !(b = false);
            break;

        default:
            break;
        }
    }

    return fail(first, iter, err, "boolean");
}

template< typename Iterator >
bool digit(Iterator first, Iterator &iter, Iterator last, int &attr,
           error_ctx_t &err)
{
    if (iter != last) {
        if (std::isdigit((unsigned char)*iter)) {
            return attr = *iter++ - '0', true;
        }
    }

    return fail(first, iter, err, "digit");
}

template< typename Iterator, typename T >
typename std::enable_if< std::is_integral_v< T >, bool >::type
int_(Iterator first, Iterator &iter, Iterator last, T &attr, error_ctx_t &err)
{
    if (iter != last) {
        std::stringstream ss;

        if (*iter == '+' || *iter == '-')
            ss << *iter++;

        bool empty = true;

        for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
            ss << *iter;

        if (!empty) {
            long long v;
            try {
                v = std::stoll(ss.str());
            } catch (const std::out_of_range &) {
                // Too large even for long long -- a malformed value, not a
                // number we can faithfully represent.  Reject it rather than
                // clamp it into a plausible-looking object number/offset/length.
                return fail(first, iter, err, "integer (out of range)");
            }
            // Likewise reject a value that fits long long but not T, rather than
            // silently truncating it (e.g. a huge /Length into an int).
            if (v > (long long)std::numeric_limits< T >::max() ||
                v < (long long)std::numeric_limits< T >::min())
                return fail(first, iter, err, "integer (out of range)");
            return attr = static_cast< T >(v), true;
        }
    }

    return fail(first, iter, err, "integer");
}

template< typename Iterator >
bool double_(Iterator first, Iterator &iter, Iterator last, double &attr,
             error_ctx_t &err)
{
    if (iter != last) {
        std::stringstream ss;

        //
        // Consume sign, if any:
        //
        if (*iter == '+' || *iter == '-')
            ss << *iter++;

        bool empty = true;

        //
        // Consume digits leading to decimal point:
        //
        for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
            ss << *iter;

        // Expect a decimal point, required by format:
        //
        if (iter == last || *iter != '.')
            return fail(first, iter, err, "'.' in real number");

        ss << *iter++;

        //
        // Consume trailing digits, if any:
        //
        for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
            ss << *iter;

        //
        // Non-conforming exponential format:
        //
        if (iter != last && (*iter == 'e' || *iter == 'E')) {
            ss << *iter++;

            if (iter != last && (*iter == '+' || *iter == '-'))
                ss << *iter++;

            empty = true;

            //
            // Consume trailing digits, if any:
            //
            for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
                ss << *iter;
        }

        if (!empty) {
            try {
                return attr = std::stod(ss.str()), true;
            } catch (const std::out_of_range &) {
                // Magnitude too large/small for double -- a malformed real,
                // not a value we can represent.  Reject rather than let the
                // exception escape the parser.
                return fail(first, iter, err, "real number (out of range)");
            }
        }
    }

    return fail(first, iter, err, "real number");
}

template< typename Iterator, typename T, typename U >
typename std::enable_if< std::is_integral_v< T > && std::is_integral_v< U >,
                         bool >::type
ints(Iterator first, Iterator &iter, Iterator last, T &a, U &b,
     error_ctx_t &err)
{
    T t;
    U u;

    if (int_(first, iter, last, t, err) && skipws(first, iter, last) &&
        int_(first, iter, last, u, err)) {
        return a = t, b = u, true;
    }

    return false;
}

} // ypdf::parser
