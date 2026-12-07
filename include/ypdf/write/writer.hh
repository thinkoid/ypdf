// -*- mode: c++; -*-
// Copyright 2026 Thinkoid, LLC

#ifndef YPDF_WRITE_WRITER_HH
#define YPDF_WRITE_WRITER_HH

// Incremental-update and clean full-rewrite PDF writer (ISO 32000-1 §7.5.6,
// §7.5.8.4).
//
// For unencrypted base documents, write_incremental() preserves the original
// PDF bytes untouched and appends new/updated indirect objects plus a matching
// xref section (classic xref table for classic/hybrid bases; /Type /XRef stream
// for PDF 1.5+ xref-stream bases).  For encrypted base documents, write()
// automatically switches to write_full(), emitting a clean unencrypted PDF
// with all live objects decrypted and unpacked from ObjStm containers.

#include <ypdf/model/doc.hh>
#include <ypdf/write/serialize.hh>

#include <map>
#include <string>

namespace ypdf::write {

struct pending_obj_t
{
    int         num = 0;
    int         gen = 0;
    ast::obj_t  val;
    bool        is_stream = false;
    std::string stream_data;
};

class writer_t
{
public:
    explicit writer_t(model::doc_t &doc);

    // Allocate the next unused indirect object number.
    int alloc_obj();

    // Stage a newly allocated indirect value or stream object.
    ast::ref_t add_object(ast::obj_t val);
    ast::ref_t add_stream(ast::dict_t dict, std::string data);

    // Stage an update to an existing (or allocated) indirect object.
    void set_object(const ast::ref_t &ref, ast::obj_t val);
    void set_stream(const ast::ref_t &ref, ast::dict_t dict, std::string data);

    // Fetch an existing indirect dictionary into the staging map (if not
    // already staged) and return a mutable pointer to it, or nullptr if the
    // object cannot be resolved to a dictionary.
    ast::dict_t *edit_dict(const ast::ref_t &ref);

    // Access the mutable trailer dictionary (initialized from doc.trailer).
    ast::dict_t &trailer() { return trailer_; }
    const ast::dict_t &trailer() const { return trailer_; }

    // Emit updated PDF bytes: incremental when base doc is unencrypted and has
    // a valid startxref, full decrypted rewrite otherwise.
    std::string write();

    // Append an incremental update matching the base file's xref format
    // (classic xref table vs xref stream).  Falls back to write_full() if the
    // base document is encrypted or lacks a valid startxref.
    std::string write_incremental();

    // Rewrite all live objects (decrypted, unpacked from ObjStm) plus staged
    // updates into a clean unencrypted PDF with a classic xref table.
    std::string write_full();

private:
    model::doc_t                   &doc_;
    int                             next_num_ = 1;
    ast::dict_t                     trailer_;
    std::map< int, pending_obj_t >  updates_;
};

} // namespace ypdf::write

#endif // YPDF_WRITE_WRITER_HH
