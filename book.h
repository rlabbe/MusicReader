#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Implements merging several musescore/musicXML/PDFs into a single book
//
// The .mrb file is a line oriented text file. "setting = value" lines apply to
// the whole book, every other line names one document, with optional fields
// after "|":
//
//   one.mscz
//   two.mscz | Score Two | Second score for the contents
//
// A document's bookmark defaults to the file name without extension, and its
// table of contents text defaults to the bookmark.
//
// The extension is optional. A bare name matches any source file with that
// stem, so "one" finds one.mscz, one.mscx or one.musicxml. One.pdf is ignored
// while a source with the same name exists, because the PDF is the result of an
// earlier conversion. Two sources with the same name are an error. A PDF is
// copied into the book as it is; anything else is converted by MuseScore first.

struct BookEntry {
    std::filesystem::path score_path; // source file, as written in the spec
    std::filesystem::path pdf_path;   // PDF that goes into the book, filled by build_book
    bool convert_to_pdf = true;       // false when score is already a PDF
    std::string bookmark_text;        // text of the outline entry
    std::string toc_text;             // text of the table of contents entry
};

struct BookSpec {
    std::filesystem::path source_path; // the .mrb file
    std::filesystem::path output_path; // the merged PDF
    bool do_outline = true;            // write PDF bookmarks
    bool has_toc = false;              // reserved, not built yet
    std::string toc_title = "Contents";
    std::vector<BookEntry> entries;
};

// Reports the document being processed and how many are done.
using BookProgressFn = std::function<void(int current, int total, const std::string& status)>;

// Called once with every file the build would replace, before anything is
// written. Return false to stop the build without touching any of them.
using BookConfirmFn = std::function<bool(const std::vector<std::filesystem::path>& existing_files)>;

// Reads spec_file into spec and checks that every document exists. Returns
// false and sets error; syntax problems name the line number.
bool parse_book_spec(const std::filesystem::path& spec_file, BookSpec& spec, std::string& error);

// Converts every document that is not already a PDF with MuseScore, merges the
// PDFs into spec.output_path, then writes the outline and the .mrd sidecar. With
// save_exports the converted PDFs are kept in the output directory, named after
// the source; otherwise they are temporary and removed. confirm_overwrite is
// asked about every existing file before the first one is replaced. Returns
// false and sets error when it fails, and leaves the existing files as they were.
bool build_book(const BookSpec& spec,
                const std::filesystem::path& musescore,
                bool save_exports,
                const BookConfirmFn& confirm_overwrite,
                const BookProgressFn& progress,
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
