// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RENDER_IMAGE_HH
#define YPDF_RENDER_IMAGE_HH

// Decode a PDF Image XObject or inline image (BI ... ID ... EI) into a Cairo
// premultiplied ARGB32 surface buffer.
//
// Supports DeviceGray, DeviceRGB, DeviceCMYK, Indexed, ICCBased (/N=1/3/4),
// Separation (1-component), 1/2/4/8/16 bits per component, /Decode arrays,
// /ImageMask stencils, and /SMask soft masks.

#include "render.hh"

#include <ypdf/model/doc.hh>

namespace ypdf::render {

struct rgba_color_t
{
    double r = 0, g = 0, b = 0, a = 1;
};

// Decode <dict> + raw stream bytes <raw> into an ARGB32 surface_t.
// <resources> is used to resolve named /ColorSpace entries; <fill_color> is
// used when /ImageMask is true.  Returns an empty surface on failure.
surface_t decode_image(model::doc_t &doc, const parser::ast::dict_t &dict,
                       const parser::ast::stream_t &raw,
                       const parser::ast::dict_t *resources,
                       const rgba_color_t &fill_color);

} // namespace ypdf::render

#endif // YPDF_RENDER_IMAGE_HH
