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
bool bool_(Iterator first, Iterator &iter, Iterator last, bool &b)
{
    if (iter != last) {
        switch (*iter) {
        case 't':
            if (lit(first, iter, last, "true"))
                return b = true;
            break;

        case 'f':
            if (lit(first, iter, last, "false"))
                return !(b = false);
            break;

        default:
            break;
        }
    }

    return false;
}

template< typename Iterator >
bool digit(Iterator, Iterator &iter, Iterator last, int &attr)
{
    if (iter != last) {
        if (std::isdigit((unsigned char)*iter)) {
            return attr = *iter++ - '0', true;
        }
    }

    return false;
}

template< typename Iterator, typename T >
typename std::enable_if< std::is_integral_v< T >, bool >::type
int_(Iterator first, Iterator &iter, Iterator last, T &attr)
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
                v = ss.str()[0] == '-'
                        ? std::numeric_limits< long long >::min()
                        : std::numeric_limits< long long >::max();
            }
            // Clamp into T's range rather than silently truncating a value that
            // fits long but not T (e.g. a huge /Length into an int).
            if (v > (long long)std::numeric_limits< T >::max())
                v = std::numeric_limits< T >::max();
            else if (v < (long long)std::numeric_limits< T >::min())
                v = std::numeric_limits< T >::min();
            return attr = static_cast< T >(v), true;
        }
    }

    return false;
}

template< typename Iterator >
bool double_(Iterator first, Iterator &iter, Iterator last, double &attr)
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
            return false;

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

        if (!empty)
            return attr = std::stod(ss.str()), true;
    }

    return false;
}

template< typename Iterator, typename T, typename U >
typename std::enable_if< std::is_integral_v< T > && std::is_integral_v< U >,
                         bool >::type
ints(Iterator first, Iterator &iter, Iterator last, T &a, U &b)
{
    T t;
    U u;

    if (int_(first, iter, last, t) && skipws(first, iter, last) &&
        int_(first, iter, last, u)) {
        return a = t, b = u, true;
    }

    return false;
}

} // ypdf::parser
