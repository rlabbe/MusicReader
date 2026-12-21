#pragma once

#include <filesystem>
#include <string>
#include <vector>

// Reads a .mrb file, which describes a book: one PDF made from several scores
// and PDFs. The format is documented in documentation\mrb_format.md.

// One document of the book, from one line of the .mrb file.
struct BookEntry {
    std::filesystem::path score_path; // source file, as written in the .mrb
    std::filesystem::path pdf_path;   // PDF that goes into the book, filled by build_book
    bool convert_to_pdf = true;       // false when score is already a PDF
    std::string bookmark_text;        // text of the outline entry
};

// The contents of an .mrb file: the book to build and its documents, in the
// order they appear in the book.
struct MRBSpecification {
    std::filesystem::path mrb_path;  // the .mrb file
    std::filesystem::path book_path; // the merged PDF
    bool do_outline = true;          // write PDF bookmarks
    std::vector<BookEntry> entries;
};

// Reads the .mrb file at mrb_path into mrb and checks that every document
// exists. Returns false and sets error; syntax problems name the line number.
bool read_mrb(const std::filesystem::path& mrb_path, MRBSpecification& mrb, std::string& error);
