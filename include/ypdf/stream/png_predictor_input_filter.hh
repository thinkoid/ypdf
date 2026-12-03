// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#ifndef YPDF_IOSTREAMS_PNG_PREDICTOR_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_PNG_PREDICTOR_INPUT_FILTER_HH

#include <ypdf/detail/defs.hh>

#include <cstdint>
#include <stdexcept>
#include <vector>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

namespace ypdf {
namespace iostreams {

struct png_predictor_input_filter_t : public boost::iostreams::input_filter
{
    png_predictor_input_filter_t(size_t ppl, size_t cpp, size_t bpc)
        : ppl_{ validate_ppl(ppl) }, cpp_{ validate_cpp(cpp) },
          bpc_{ validate_bpc(bpc) }, cpl_{ ppl_ * cpp_ },
          Bpp_{ (cpp_ * bpc_ + 7) / 8 },
          Bpl_{ ((cpl_ * bpc_ + 7) / 8) + Bpp_ }, // a pixel more than line size
          line_(Bpl_, 0), prev_(Bpl_, 0)
    {
        pos_ = Bpl_;
    }

    template< typename Source > int get(Source &src)
    {
        return eof_ ? EOF : do_get(src);
    }

    template< typename Source > void close(Source &)
    {
        eof_ = true;
    }

private:
    static size_t validate_ppl(size_t ppl)
    {
        if (ppl == 0)
            throw std::invalid_argument("PNG predictor /Columns must be > 0");
        return ppl;
    }

    static size_t validate_cpp(size_t cpp)
    {
        if (cpp == 0 || cpp > 32)
            throw std::invalid_argument("PNG predictor /Colors out of range");
        return cpp;
    }

    static size_t validate_bpc(size_t bpc)
    {
        if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)
            throw std::invalid_argument("PNG predictor /BitsPerComponent out of range");
        return bpc;
    }

    template< typename Source > void getline(Source &src) {
        namespace bios = ::boost::iostreams;

        int pred = 0;

        if (EOF == (pred = bios::get(src))) {
            eof_ = true;
            return;
        }

        if (pred < 0 || pred > 4) {
            eof_ = true;
            throw std::runtime_error("invalid PNG predictor tag");
        }

        prev_ = line_;

        for (size_t i = Bpp_; i < Bpl_; ++i) {
            const int ci = bios::get(src);

            if (EOF == ci) {
                if (i > Bpp_) {
                    // Allow incomplete lines
                    break;
                } else {
                    eof_ = true;
                    return;
                }
            }

            const uint8_t raw = static_cast< uint8_t >(ci);

            switch (pred) {
            case 1: // PNG sub
                line_[i] = uint8_t(line_[i - Bpp_] + raw);
                break;

            case 2: // PNG up
                line_[i] = uint8_t(prev_[i] + raw);
                break;

            case 3: // PNG average
                line_[i] = uint8_t(((int(line_[i - Bpp_]) + int(prev_[i])) / 2) + raw);
                break;

            case 4: { // PNG Paeth algorithm
                const int a = line_[i - Bpp_];
                const int b = prev_[i];
                const int c = prev_[i - Bpp_];

                const int p = a + b - c;

                int pa = p - a; if (pa < 0) pa = -pa;
                int pb = p - b; if (pb < 0) pb = -pb;
                int pc = p - c; if (pc < 0) pc = -pc;

                if      (pa <= pb && pa <= pc) line_[i] = uint8_t(a + raw);
                else if (pb <= pc)             line_[i] = uint8_t(b + raw);
                else                           line_[i] = uint8_t(c + raw);
            } break;

            case 0: // PNG none
            default:
                line_[i] = raw;
                break;
            }
        }

        pos_ = Bpp_;
    }

    template< typename Source > int do_get(Source &src)
    {
        if (pos_ >= Bpl_)
            getline(src);

        return eof_ ? EOF : line_[pos_++];
    }

private:
    size_t ppl_, cpp_, bpc_, cpl_, Bpp_, Bpl_;

    bool eof_ = false;

    std::vector< uint8_t > line_;
    std::vector< uint8_t > prev_;
    std::size_t pos_ = 0;
};

} // namespace iostreams
} // namespace ypdf

#endif // YPDF_IOSTREAMS_PNG_PREDICTOR_INPUT_FILTER_HH
