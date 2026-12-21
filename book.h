#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Implements merging several musescore/musicXML/PDFs into a single book
//
// The .mrb file is a line oriented text file. "setting = value" lines apply to
// the whole book, every other line names one document, with an optional
// bookmark after "|":
//
//   one.mscz
//   two.mscz | Score Two
//
// A document's bookmark defaults to the file name without extension.
//
// The extension is optional. A bare name matches any source file with that
// stem, so "one" finds one.mscz, one.mscx or one.musicxml. One.pdf is ignored
// while a source with the same name exists, because the PDF is the result of an
// earlier conversion. Two sources with the same name are an error. A PDF is
// copied into the book as it is; anything else is converted by MuseScore first.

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

// Reports the document being processed and how many are done.
using BookProgressFn = std::function<void(int current, int total, const std::string& status)>;

// Called once with every file the build would replace, before anything is
// written. Return false to stop the build without touching any of them.
using BookConfirmFn = std::function<bool(const std::vector<std::filesystem::path>& existing_files)>;

// Reads the .mrb file at mrb_path into mrb and checks that every document
// exists. Returns false and sets error; syntax problems name the line number.
bool read_mrb(const std::filesystem::path& mrb_path, MRBSpecification& mrb, std::string& error);

// Converts every document that is not already a PDF with MuseScore, merges the
// PDFs into mrb.book_path, then writes the outline and the .mrd sidecar. With
// save_exports the converted PDFs are kept in the output directory, named after
// the source; otherwise they are temporary and removed. confirm_overwrite is
// asked about every existing file before the first one is replaced. Sets
// saved_exports to the converted PDFs it kept. Returns false and sets error when
// it fails, and leaves the existing files as they were.
bool build_book(const MRBSpecification& mrb,
                const std::filesystem::path& musescore,
                bool save_exports,
                const BookConfirmFn& confirm_overwrite,
                const BookProgressFn& progress,
                std::vector<std::filesystem::path>& saved_exports,
                std::string& error);

// A build_book that is interrupted, for example by a crash, can leave backup
// copies of the files it was replacing. Call these at startup, before any
// document is opened:
//
//   bool answer = false;
//   if (find_unfinished_build(book_path, leftover_files))
//       show book_path and leftover_files, ask whether to delete the files
//   clear_unfinished_build(answer);
//
// Always call clear_unfinished_build, so the record of the build is removed
// even when find_unfinished_build cannot read it.

// True when the last build_book did not finish. Sets book_path to the book it
// was building, and leftover_files to the backup copies it left behind, which
// may be empty.
bool find_unfinished_build(std::filesystem::path& book_path, std::vector<std::filesystem::path>& leftover_files);

// Forgets the unfinished build, so find_unfinished_build returns false until
// the next build is interrupted. Deletes leftover_files when
// delete_leftover_files is true.
void clear_unfinished_build(bool delete_leftover_files);
