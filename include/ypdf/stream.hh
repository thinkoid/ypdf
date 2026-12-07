// -*- mode: c++; -*-
// Copyright 2020 Thinkoid, LLC

#ifndef YPDF_STREAM_HH
#define YPDF_STREAM_HH

#include <ypdf/detail/defs.hh>

#include <ypdf/stream/ascii85_input_filter.hh>
#include <ypdf/stream/ascii85_output_filter.hh>

#include <ypdf/stream/asciihex_input_filter.hh>
#include <ypdf/stream/asciihex_output_filter.hh>

#include <ypdf/stream/flate_input_filter.hh>
#include <ypdf/stream/lzw_input_filter.hh>
#include <ypdf/stream/lzw_output_filter.hh>

#include <ypdf/stream/runlength_input_filter.hh>

#include <ypdf/stream/png_predictor_input_filter.hh>
#include <ypdf/stream/tiff_predictor_input_filter.hh>

#ifdef YPDF_HAVE_IMAGE_CODECS
#include <ypdf/stream/dct_input_filter.hh>
#include <ypdf/stream/ccittfax_input_filter.hh>
#include <ypdf/stream/jbig2_input_filter.hh>
#include <ypdf/stream/jpx_input_filter.hh>
#endif

#endif // YPDF_STREAM_HH
