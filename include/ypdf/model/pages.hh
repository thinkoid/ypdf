// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_MODEL_PAGES_HH
#define YPDF_MODEL_PAGES_HH

// Page-tree walker over a loaded doc_t (ISO 32000-1 §7.7.3).
//
// Walks /Root -> /Pages -> /Kids depth-first with a visited-node cycle guard,
// propagating the four inheritable page attributes (/MediaBox, /CropBox,
// /Resources, /Rotate) down the tree.  Plain values all the way -- pointers
// inside page_t borrow from doc.cache and remain stable across later fetches.

#include <ypdf/model/doc.hh>

#include <optional>
#include <string>
#include <vector>

namespace ypdf::model {

struct rect_t
{
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

inline bool operator==(const rect_t &a, const rect_t &b)
{
    return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2;
}

inline bool operator!=(const rect_t &a, const rect_t &b)
{
    return !(a == b);
}

struct page_t
{
    ast::ref_t              ref{};
    const ast::dict_t      *dict = nullptr;
    std::optional< rect_t > media_box;
    std::optional< rect_t > crop_box;
    const ast::dict_t      *resources = nullptr;
    int                     rotate = 0;
};

// Walk the document's page tree and return every reachable leaf page in
// document order.  Empty when the document has no usable /Root -> /Pages tree.
std::vector< page_t > pages(doc_t &);

// Effective /CropBox for <page>: /CropBox clipped to /MediaBox (ISO 32000-1
// §14.11.2.1), defaulting to /MediaBox when /CropBox is absent or disjoint.
// Coordinates are normalized (x1 <= x2, y1 <= y2).
std::optional< rect_t > effective_crop_box(const page_t &);

// Decode and concatenate a page's /Contents stream(s) -- handling both a
// single indirect stream and an array of stream refs, separated by '\n' per
// §7.7.3.3.  Returns an empty string when the page has no /Contents, or
// nullopt when a content stream cannot be resolved or decoded.
std::optional< std::string > contents(doc_t &, const page_t &);

} // namespace ypdf::model

#endif // YPDF_MODEL_PAGES_HH
