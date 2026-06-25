// -*- mode: c++; -*-
// Copyright 2020- Thinkoid, LLC

#ifndef YPDF_IOSTREAMS_JBIG2_INPUT_FILTER_HH
#define YPDF_IOSTREAMS_JBIG2_INPUT_FILTER_HH

#include <ypdf/detail/defs.hh>

#include <cstdint>
#include <vector>

extern "C" {
#include <jbig2.h> // uses uint32_t etc. -- needs <cstdint> in scope first
}

#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/read.hpp>

namespace ypdf {
namespace iostreams {

//
// Input filter for JBIG2Decode streams (PDF spec §7.4.7), via jbig2dec.
//
// jbig2dec has no streaming interface, so this filter accumulates the whole
// compressed source on the first get(), decodes the page, and then serves the
// MSB-packed 1bpp rows from the decoded buffer.  The optional shared globals
// segment (/DecodeParms /JBIG2Globals) is supplied to the constructor.
//
struct jbig2_input_filter_t : public boost::iostreams::input_filter
{
    jbig2_input_filter_t() = default;

    explicit jbig2_input_filter_t(std::vector< unsigned char > globals)
        : globals_(std::move(globals))
    { }

    template< typename Source >
    int get(Source &src)
    {
        if (eof_)
            return EOF;

        if (!init_)
            init(src);

        if (pos_ >= decoded_.size())
            return eof_ = true, EOF;

        return static_cast< unsigned char >(decoded_[pos_++]);
    }

    template< typename Source >
    void close(Source &)
    {
        eof_  = false;
        init_ = false;
        pos_  = 0;
        decoded_.clear();
    }

private:
    // jbig2dec is chatty on malformed data; swallow its diagnostics.
    static void quiet(void *, const char *, Jbig2Severity, uint32_t) { }

    template< typename Source >
    void init(Source &src)
    {
        namespace bios = boost::iostreams;

        std::vector< unsigned char > image;
        image.reserve(4096);

        for (int c; EOF != (c = bios::get(src));)
            image.push_back(static_cast< unsigned char >(c));

        if (!image.empty())
            decode(image);

        init_ = true;
    }

    void decode(const std::vector< unsigned char > &image)
    {
        // Optional shared globals segment (JBIG2Globals) -> global context.
        Jbig2GlobalCtx *gctx = nullptr;
        if (!globals_.empty()) {
            Jbig2Ctx *gc = jbig2_ctx_new(nullptr, JBIG2_OPTIONS_EMBEDDED,
                                         nullptr, quiet, nullptr);
            if (gc) {
                jbig2_data_in(gc, globals_.data(), globals_.size());
                gctx = jbig2_make_global_ctx(gc); // consumes gc
            }
        }

        Jbig2Ctx *ctx = jbig2_ctx_new(nullptr, JBIG2_OPTIONS_EMBEDDED, gctx,
                                      quiet, nullptr);
        if (!ctx) {
            if (gctx)
                jbig2_global_ctx_free(gctx);
            return;
        }

        if (jbig2_data_in(ctx, image.data(), image.size()) == 0 &&
            jbig2_complete_page(ctx) == 0) {
            Jbig2Image *img = jbig2_page_out(ctx);
            if (img && img->data) {
                const unsigned rowbytes = (img->width + 7) >> 3;
                decoded_.resize(std::size_t(rowbytes) * img->height);
                for (unsigned y = 0; y < img->height; ++y) {
                    const unsigned char *s =
                        img->data + std::size_t(y) * img->stride;
                    unsigned char *d =
                        decoded_.data() + std::size_t(y) * rowbytes;
                    for (unsigned b = 0; b < rowbytes; ++b)
                        d[b] = static_cast< unsigned char >(s[b] ^ 0xff);
                }
            }
            if (img)
                jbig2_release_page(ctx, img);
        }

        jbig2_ctx_free(ctx);
        if (gctx)
            jbig2_global_ctx_free(gctx);
    }

private:
    std::vector< unsigned char > globals_;
    std::vector< unsigned char > decoded_;
    std::size_t                  pos_  = 0;
    bool                         eof_  = false;
    bool                         init_ = false;
};

} // namespace iostreams
} // namespace ypdf

#endif // YPDF_IOSTREAMS_JBIG2_INPUT_FILTER_HH
