// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#ifndef YPDF_IOSTREAMS_TIFF_PREDICTOR_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_TIFF_PREDICTOR_INPUT_FILTER_HH

#include <ypdf/detail/defs.hh>

#include <cstdint>
#include <stdexcept>
#include <vector>

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

namespace ypdf {
namespace iostreams {

// Input filter for the TIFF Predictor 2 (horizontal differencing) used with
// LZWDecode / FlateDecode (PDF spec §7.4.4.4).  Unlike the PNG predictors there
// is no per-row tag byte: each row is a raw component stream whose samples are
// stored as deltas from the previous same-component sample on the line.  This
// mirrors png_predictor_input_filter_t's buffer geometry (a leading Bpp_-byte
// pad acting as the zero-valued "previous pixel").
struct tiff_predictor_input_filter_t : public boost::iostreams::input_filter
{
    tiff_predictor_input_filter_t(size_t ppl, size_t cpp, size_t bpc)
        : ppl_{ validate_ppl(ppl) }, cpp_{ validate_cpp(cpp) },
          bpc_{ validate_bpc(bpc) }, cpl_{ ppl_ * cpp_ },
          Bpp_{ (cpp_ * bpc_ + 7) / 8 },
          Bpl_{ ((cpl_ * bpc_ + 7) / 8) + Bpp_ }, // a pixel more than line size
          line_(Bpl_, 0)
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
            throw std::invalid_argument("TIFF predictor /Columns must be > 0");
        return ppl;
    }

    static size_t validate_cpp(size_t cpp)
    {
        if (cpp == 0 || cpp > 32)
            throw std::invalid_argument("TIFF predictor /Colors out of range");
        return cpp;
    }

    static size_t validate_bpc(size_t bpc)
    {
        if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)
            throw std::invalid_argument("TIFF predictor /BitsPerComponent out of range");
        return bpc;
    }
    template< typename Source > void getline(Source &src) {
        namespace bios = ::boost::iostreams;

        // Read one raw row of component bytes into [Bpp_, Bpl_).  The leading
        // [0, Bpp_) pad stays zero and serves as the previous pixel.
        for (size_t i = Bpp_; i < Bpl_; ++i) {
            int c;

            if (EOF == (c = bios::get(src))) {
                if (i > Bpp_)
                    break; // allow incomplete trailing rows
                eof_ = true;
                return;
            }

            line_[i] = uint8_t(c);
        }

        if (bpc_ == 8) {
            for (size_t i = Bpp_; i < Bpl_; ++i)
                line_[i] += line_[i - cpp_];
        } else if (bpc_ == 16) {
            for (size_t i = Bpp_; i + 1 < Bpl_; i += 2) {
                int c = ((line_[i] + line_[i - 2 * cpp_]) << 8) +
                        line_[i + 1] + line_[i + 1 - 2 * cpp_];
                line_[i]     = uint8_t(c >> 8);
                line_[i + 1] = uint8_t(c & 0xff);
            }
        } else {
            uint8_t upleftbuf[32] = { 0 };

            size_t bitMask = (size_t(1) << bpc_) - 1;
            size_t inBuf = 0, outBuf = 0;
            int    ibpc = 0, outBits = 0;
            size_t j = Bpp_, k = Bpp_;

            for (size_t i = 0; i < ppl_; ++i) {
                for (size_t kk = 0; kk < cpp_; ++kk) {
                    if (ibpc < int(bpc_)) {
                        inBuf = (inBuf << 8) | (line_[j++] & 0xff);
                        ibpc += 8;
                    }
                    upleftbuf[kk] = uint8_t(
                        (upleftbuf[kk] + (inBuf >> (ibpc - bpc_))) & bitMask);
                    ibpc -= int(bpc_);
                    outBuf = (outBuf << bpc_) | upleftbuf[kk];
                    outBits += int(bpc_);
                    if (outBits >= 8) {
                        line_[k++] = uint8_t(outBuf >> (outBits - 8));
                        outBits -= 8;
                    }
                }
            }

            if (outBits > 0) {
                line_[k++] = uint8_t((outBuf << (8 - outBits)) +
                                     (inBuf & ((1 << (8 - outBits)) - 1)));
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
    std::size_t pos_ = 0;
};

} // namespace iostreams
} // namespace ypdf

#endif // YPDF_IOSTREAMS_TIFF_PREDICTOR_INPUT_FILTER_HH
