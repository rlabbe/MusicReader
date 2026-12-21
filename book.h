#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "mrb_file.h"

// Builds a book: one PDF made from several scores and PDFs, in a given order,
// with a bookmark for each one. read_mrb in mrb_file.h reads the .mrb file
// that describes the book.
//
//   1. build_book converts each score to PDF with MuseScore, merges the PDFs
//      into the book, and writes the bookmarks. When the build fails, the
//      existing files are left as they were.
//   2. find_unfinished_build and clear_unfinished_build clean up after a build
//      that was interrupted, for example by a crash.

// Reports the document being processed and how many are done.
using BookProgressFn = std::function<void(int current, int total, const std::string& status)>;

// Called once with every file the build would replace, before anything is
// written. Return false to stop the build without touching any of them.
using BookConfirmFn = std::function<bool(const std::vector<std::filesystem::path>& existing_files)>;

// Converts every document that is not already a PDF with MuseScore, merges the
// PDFs into mrb.book_path, then writes the outline and the book's .mrd file. With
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
