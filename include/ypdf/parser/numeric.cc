// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#include <ypdf/parser/lit.hh>
#include <ypdf/parser/error.hh>
#include <ypdf/parser/numeric.hh>
#include <ypdf/parser/skip.hh>

#include <charconv>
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
        std::string buf;

        if (*iter == '+')
            ++iter; // std::from_chars rejects a leading '+'
        else if (*iter == '-')
            buf.push_back(*iter++);

        bool empty = true;

        for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
            buf.push_back(*iter);

        if (!empty) {
            T v{};
            const auto [ptr, ec] =
                std::from_chars(buf.data(), buf.data() + buf.size(), v);
            if (ec != std::errc{} || ptr != buf.data() + buf.size()) {
                // Out of range for T -- reject rather than silently clamping
                // into a plausible-looking object number, offset, or length.
                return fail(first, iter, err, "integer (out of range)");
            }
            return attr = v, true;
        }
    }

    return fail(first, iter, err, "integer");
}

template< typename Iterator >
bool double_(Iterator first, Iterator &iter, Iterator last, double &attr,
             error_ctx_t &err)
{
    if (iter != last) {
        std::string buf;

        //
        // Consume sign, if any:
        //
        if (*iter == '+')
            ++iter; // std::from_chars rejects a leading '+'
        else if (*iter == '-')
            buf.push_back(*iter++);

        bool empty = true;

        //
        // Consume digits leading to decimal point:
        //
        for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
            buf.push_back(*iter);

        // Expect a decimal point, required by format:
        //
        if (iter == last || *iter != '.')
            return fail(first, iter, err, "'.' in real number");

        buf.push_back(*iter++);

        //
        // Consume trailing digits, if any:
        //
        for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
            buf.push_back(*iter);

        //
        // Non-conforming exponential format:
        //
        if (iter != last && (*iter == 'e' || *iter == 'E')) {
            buf.push_back(*iter++);

            if (iter != last && (*iter == '+' || *iter == '-'))
                buf.push_back(*iter++);

            empty = true;

            //
            // Consume trailing digits, if any:
            //
            for (; iter != last && std::isdigit((unsigned char)*iter); ++iter, empty = false)
                buf.push_back(*iter);
        }

        if (!empty) {
            double v = 0;
            const auto [ptr, ec] =
                std::from_chars(buf.data(), buf.data() + buf.size(), v);
            if (ec == std::errc::result_out_of_range) {
                // Magnitude too large/small for double -- a malformed real,
                // not a value we can represent.  Reject cleanly.
                return fail(first, iter, err, "real number (out of range)");
            }
            if (ec == std::errc{} && ptr == buf.data() + buf.size())
                return attr = v, true;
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
