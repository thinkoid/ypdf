// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_RENDER_FUNC_HH
#define YPDF_RENDER_FUNC_HH

// PDF Function evaluator (ISO 32000-1 §7.10) for ypdf-render:
//   - Type 0: Sampled functions (1..4 inputs, multilinear interpolation)
//   - Type 2: Exponential interpolation
//   - Type 3: Stitching functions
//   - Type 4: PostScript calculator subset (Table 42)
//   - /Identity name and arrays of 1-output functions (used by /Shading)

#include <ypdf/model/doc.hh>

#include <vector>

namespace ypdf::render {

bool eval_function(model::doc_t &doc, const parser::ast::obj_t &fn_obj,
                   const std::vector< double > &in,
                   std::vector< double > &out,
                   int depth = 0);

} // namespace ypdf::render

#endif // YPDF_RENDER_FUNC_HH
