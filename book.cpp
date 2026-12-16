#include "book.h"

#include <cctype>
#include <fstream>
#include <memory>
#include <set>
#include <thread>

#include <QEventLoop>
#include <QProcess>

#pragma warning(push, 0)
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#pragma warning(pop)

#include "bookmark.h"
#include "document_info.h"
#include "fitz_utils.h"
#include "logger.h"
#include "utils.h"

namespace {

std::string trim(const std::string& text)
{
    const size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return {};

    const size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}


std::string to_lower(std::string text)
{
    for (char& c : text)
        c = std::tolower(static_cast<unsigned char>(c));
    return text;
}


// Splits on the separator without any escaping, which is why the spec uses '|':
// Windows does not allow it in a file name.
std::vector<std::string> split_fields(const std::string& line, char separator)
{
    std::vector<std::string> fields;

    size_t start = 0;
    while (true) {
        const size_t end = line.find(separator, start);
        fields.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos)
            return fields;
        start = end + 1;
    }
}


bool parse_on_off(const std::string& value, bool& result)
{
    if (value == "on" || value == "true" || value == "1") {
        result = true;
        return true;
    }
    if (value == "off" || value == "false" || value == "0") {
        result = false;
        return true;
    }
    return false;
}


std::string line_error(int line_number, const std::string& text)
{
    return "line " + std::to_string(line_number) + ": " + text;
}


// True when the path names a regular file with the .pdf extension, in any case.
bool is_pdf(const std::filesystem::path& path)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
        return false;

    std::u8string extension = path.extension().u8string();
    for (char8_t& c : extension) {
        if (c >= u8'A' && c <= u8'Z')
            c = static_cast<char8_t>(c - u8'A' + u8'a');
    }
    return extension == u8".pdf";
}


// Resolves the name of a document to a file in directory.
//
// A name written with an extension is taken as written. A bare name matches any
// file with that stem, which is how "one" finds one.mscz, one.musicxml or
// one.pdf. Two files with the same stem are ambiguous and reported as an error.
bool resolve_document_path(const std::filesystem::path& directory,
                           const std::string& name,
                           std::filesystem::path& result,
                           std::string& error)
{
    std::filesystem::path candidate = directory / name;

    std::error_code exists_error;
    if (!candidate.extension().empty()) {
        if (!std::filesystem::is_regular_file(candidate, exists_error)) {
            error = "file not found: " + path_to_utf8(candidate);
            return false;
        }

        result = candidate;
        return true;
    }

    // A file with no extension at all is taken as it is.
    if (std::filesystem::is_regular_file(candidate, exists_error)) {
        result = candidate;
        return true;
    }

    std::filesystem::path wanted = candidate.filename();
    std::filesystem::path parent = candidate.parent_path();
    std::filesystem::path search_directory = parent.empty() ? std::filesystem::path(".") : parent;

    // A PDF with the same name is the result of an earlier conversion, so it
    // never makes the name ambiguous. Only two sources with the same name do.
    std::vector<std::filesystem::path> sources;
    std::vector<std::filesystem::path> pdfs;

    std::error_code iterate_error;
    for (const auto& entry : std::filesystem::directory_iterator(search_directory, iterate_error)) {
        std::error_code status_error;
        if (!entry.is_regular_file(status_error) || status_error)
            continue;

        // The spec spelling with this entry's extension. equivalent() asks the
        // volume whether that name is this entry, so its case rules decide.
        std::filesystem::path spelled =
            search_directory / (wanted.native() + entry.path().extension().native());

        std::error_code equivalent_error;
        if (!std::filesystem::equivalent(spelled, entry.path(), equivalent_error))
            continue;

        if (is_pdf(entry.path()))
            pdfs.push_back(entry.path());
        else
            sources.push_back(entry.path());
    }

    if (iterate_error) {
        error = "cannot read " + path_to_utf8(search_directory) + ": " + iterate_error.message();
        return false;
    }

    if (sources.size() == 1) {
        result = sources.front();
        return true;
    }

    if (sources.size() > 1) {
        std::string names;
        for (const auto& source : sources) {
            if (!names.empty())
                names += ", ";
            names += path_to_utf8(source.filename());
        }
        error = "'" + name + "' matches more than one file: " + names;
        return false;
    }

    if (pdfs.size() == 1) {
        result = pdfs.front();
        return true;
    }

    error = "no file matches '" + name + "'";
    return false;
}


// Converts every entry that is not already a PDF, and calls progress for every
// entry in spec order.
//
// Up to max_parallel_exports MuseScore processes run at the same time, each
// writing the PDF of one score. The next document starts as soon as any process
// ends, so a slow score never holds the other slots idle. progress is called on
// this thread before each document starts. Returns false with error set when a
// conversion fails, and leaves no MuseScore process running.
bool export_entries(const std::filesystem::path& musescore,
                    const std::vector<BookEntry>& entries,
                    const BookProgressFn& progress,
                    std::string& error)
{
    if (!std::filesystem::exists(musescore)) {
        error = "MuseScore program not found: " + path_to_utf8(musescore);
        return false;
    }

    const int total = static_cast<int>(entries.size());
    const QString program = QString::fromStdU16String(musescore.u16string());

    struct Job {
        size_t entry_index;
        std::unique_ptr<QProcess> process;
        bool reported = false;
    };

    // Every job started. The process signal handlers refer to a Job, so it must
    // outlive its QProcess.
    std::vector<std::unique_ptr<Job>> jobs;

    size_t next_entry = 0;
    int running = 0;
    bool failed = false;

    QEventLoop loop;

    std::function<void()> start_pending;
    std::function<void(Job*, std::string)> finish_job;

    // Starts "musescore -o <pdf> <score>" and returns before it ends.
    const auto start_job = [&](size_t entry_index) {
        const BookEntry& entry = entries[entry_index];

        auto job = std::make_unique<Job>();
        job->entry_index = entry_index;
        job->process = std::make_unique<QProcess>();

        Job* job_ptr = job.get();
        QProcess* process = job->process.get();
        jobs.push_back(std::move(job));

        process->setProgram(program);
        process->setArguments({"-o", QString::fromStdU16String(entry.pdf_path.u16string()),
                               QString::fromStdU16String(entry.score_path.u16string())});

        const auto on_finished = [&, job_ptr](int exit_code, QProcess::ExitStatus status) {
            const BookEntry& finished_entry = entries[job_ptr->entry_index];
            if (status != QProcess::NormalExit || exit_code != 0 || !std::filesystem::exists(finished_entry.pdf_path)) {
                finish_job(job_ptr, "MuseScore failed with exit code " + std::to_string(exit_code) + " for " +
                                        path_to_utf8(finished_entry.score_path));
                return;
            }
            finish_job(job_ptr, {});
        };
        QObject::connect(process, &QProcess::finished, process, on_finished);

        const auto on_error = [&, job_ptr](QProcess::ProcessError process_error) {
            if (process_error != QProcess::FailedToStart)
                return;

            const BookEntry& failed_entry = entries[job_ptr->entry_index];
            finish_job(job_ptr,
                       "Cannot start " + path_to_utf8(musescore) + " for " + path_to_utf8(failed_entry.score_path));
        };
        QObject::connect(process, &QProcess::errorOccurred, process, on_error);

        // Counted before start(), because a process that cannot be created
        // reports the error before start() returns.
        ++running;
        process->start();
    };

    // Records the result of one process and fills the slot it held.
    finish_job = [&](Job* job, std::string failure) {
        if (job->reported)
            return;
        job->reported = true;
        --running;

        if (!failure.empty() && !failed) {
            failed = true;
            error = std::move(failure);
        }

        start_pending();
    };

    int max_parallel_exports = std::max(int(std::thread::hardware_concurrency()), 2);

    // Reports the entries that are next in spec order and starts the documents
    // that fit in the free slots.
    start_pending = [&]() {
        while (!failed && running < max_parallel_exports && next_entry < entries.size()) {
            const size_t index = next_entry;
            const BookEntry& entry = entries[index];
            ++next_entry;

            if (!entry.convert_to_pdf) {
                if (progress)
                    progress(static_cast<int>(index), total, "Adding " + path_to_utf8(entry.score_path.filename()));
                continue;
            }

            if (progress)
                progress(static_cast<int>(index), total, "Exporting " + path_to_utf8(entry.score_path.filename()));

            start_job(index);
        }

        if (running == 0 && (failed || next_entry >= entries.size()))
            loop.quit();
    };

    start_pending();
    if (running > 0)
        loop.exec();

    return !failed;
}

} // namespace


bool parse_book_spec(const std::filesystem::path& spec_file, BookSpec& spec, std::string& error)
{
    spec = BookSpec {};
    spec.source_path = spec_file;

    std::ifstream file(spec_file);
    if (!file.is_open()) {
        error = "Cannot open " + path_to_utf8(spec_file);
        return false;
    }

    const std::filesystem::path directory = spec_file.parent_path();
    std::string output_name;

    std::string line;
    int line_number = 0;
    while (std::getline(file, line)) {
        ++line_number;
        line = trim(line);
        if (line.empty() || line.front() == '#')
            continue;

        const size_t equals = line.find('=');
        if (equals != std::string::npos) {
            const std::string key = trim(line.substr(0, equals));
            const std::string value = trim(line.substr(equals + 1));

            if (key == "output") {
                output_name = value;
            } else if (key == "outline") {
                if (!parse_on_off(to_lower(value), spec.do_outline)) {
                    error = line_error(line_number, "outline must be on or off, not '" + value + "'");
                    return false;
                }
            } else if (key == "toc") {
                if (!parse_on_off(to_lower(value), spec.has_toc)) {
                    error = line_error(line_number, "toc must be on or off, not '" + value + "'");
                    return false;
                }
            } else if (key == "toc_title") {
                spec.toc_title = value;
            } else {
                error = line_error(line_number, "unknown setting '" + key + "'");
                return false;
            }
            continue;
        }

        const std::vector<std::string> fields = split_fields(line, '|');

        const std::string name = trim(fields[0]);
        if (name.empty()) {
            error = line_error(line_number, "no file name");
            return false;
        }

        BookEntry entry;
        std::string resolve_error;
        if (!resolve_document_path(directory, name, entry.score_path, resolve_error)) {
            error = line_error(line_number, resolve_error);
            return false;
        }

        entry.convert_to_pdf = !is_pdf(entry.score_path);

        const std::string stem = path_to_utf8(entry.score_path.stem());

        if (fields.size() > 1)
            entry.bookmark_text = trim(fields[1]);
        if (entry.bookmark_text.empty())
            entry.bookmark_text = stem;

        if (fields.size() > 2)
            entry.toc_text = trim(fields[2]);
        if (entry.toc_text.empty())
            entry.toc_text = entry.bookmark_text;

        spec.entries.push_back(entry);
    }

    if (spec.entries.empty()) {
        error = "No documents in " + path_to_utf8(spec_file);
        return false;
    }

    if (output_name.empty())
        output_name = path_to_utf8(spec_file.stem()) + ".pdf";

    spec.output_path = directory / output_name;
    return true;
}


bool build_book(const BookSpec& spec,
                const std::filesystem::path& musescore,
                bool save_exports,
                const BookConfirmFn& confirm_overwrite,
                const BookProgressFn& progress,
                std::string& error)
{
    const int total = static_cast<int>(spec.entries.size());
    if (total == 0) {
        error = "The book has no documents";
        return false;
    }

    std::vector<BookEntry> entries = spec.entries;

    // Converted scores go to the temp directory, never next to the sources.
    std::error_code directory_error;
    const std::filesystem::path work_directory =
        std::filesystem::temp_directory_path(directory_error) / "MusicReaderBook";
    if (directory_error) {
        error = "Cannot find the temporary directory";
        return false;
    }
    std::filesystem::create_directories(work_directory, directory_error);
    if (directory_error) {
        error = "Cannot create " + path_to_utf8(work_directory) + ": " + directory_error.message();
        return false;
    }

    // With save_exports each converted document keeps its own PDF next to the
    // book. Where every PDF goes is decided before anything is written, so the
    // files that would be replaced can be confirmed up front. The book's own
    // file name is claimed first, so a document with the same name cannot
    // overwrite it.
    const std::filesystem::path output_directory = spec.output_path.parent_path();
    std::set<std::filesystem::path> export_paths;
    export_paths.insert(spec.output_path);

    for (int i = 0; i < total; ++i) {
        if (!entries[i].convert_to_pdf) {
            entries[i].pdf_path = entries[i].score_path;
            continue;
        }

        const std::string stem = path_to_utf8(entries[i].score_path.stem());

        if (save_exports) {
            std::filesystem::path export_path = output_directory / (stem + ".pdf");
            for (int suffix = 2; export_paths.count(export_path) != 0; ++suffix)
                export_path = output_directory / (stem + "_" + std::to_string(suffix) + ".pdf");

            export_paths.insert(export_path);
            entries[i].pdf_path = export_path;
        } else {
            entries[i].pdf_path = work_directory / (std::to_string(i + 1) + "_" + stem + ".pdf");
        }
    }

    // Every temporary file the build creates is removed when this function
    // returns, whatever the result. Saved exports are files the user asked for
    // and stay.
    struct TemporaryFiles {
        std::vector<std::filesystem::path> paths;

        ~TemporaryFiles()
        {
            std::error_code ignored;
            for (const std::filesystem::path& path : paths)
                std::filesystem::remove(path, ignored);
        }
    } temporary_files;

    for (const BookEntry& entry : entries) {
        if (entry.convert_to_pdf && !save_exports)
            temporary_files.paths.push_back(entry.pdf_path);
    }

    if (confirm_overwrite) {
        std::vector<std::filesystem::path> existing_files;
        std::error_code exists_error;

        if (std::filesystem::exists(spec.output_path, exists_error))
            existing_files.push_back(spec.output_path);

        if (save_exports) {
            for (const BookEntry& entry : entries) {
                if (entry.convert_to_pdf && std::filesystem::exists(entry.pdf_path, exists_error))
                    existing_files.push_back(entry.pdf_path);
            }
        }

        if (!existing_files.empty() && !confirm_overwrite(existing_files)) {
            error = "Overwrite declined";
            return false;
        }
    }

    if (!export_entries(musescore, entries, progress, error))
        return false;

    if (spec.has_toc)
        logger::warning("The table of contents is not built yet, creating the book without it");

    // Count pages first, so the bookmarks carry final page numbers and the
    // output file can be written in one go at the end.
    std::vector<int> page_counts(entries.size());

    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_UNLIMITED);
    if (!ctx) {
        error = "Cannot create the mupdf context";
        return false;
    }

    fz_try(ctx)
    {
        fz_register_document_handlers(ctx);

        for (size_t i = 0; i < entries.size(); ++i) {
            const std::string pdf_path = path_to_utf8(entries[i].pdf_path);
            fz_document* document = fz_open_document(ctx, pdf_path.c_str());
            page_counts[i] = fz_count_pages(ctx, document);
            fz_drop_document(ctx, document);
        }
    }
    fz_catch(ctx)
    {
        error = std::string("Cannot read an exported PDF: ") + fz_caught_message(ctx);
        fz_drop_context(ctx);
        return false;
    }

    std::vector<Bookmark> bookmarks;
    int page = 1;
    for (size_t i = 0; i < entries.size(); ++i) {
        bookmarks.emplace_back(entries[i].bookmark_text, page);
        page += page_counts[i];
    }

    if (progress)
        progress(total, total, "Merging");

    // Written next to the output and renamed over it at the end, so a failure
    // leaves the previous book in place.
    const std::filesystem::path temporary =
        spec.output_path.parent_path() / (path_to_utf8(spec.output_path.stem()) + ".tmp.pdf");
    temporary_files.paths.push_back(temporary);

    pdf_document* merged = nullptr;
    fz_try(ctx)
    {
        merged = pdf_create_document(ctx);

        for (size_t i = 0; i < entries.size(); ++i) {
            const std::string pdf_path = path_to_utf8(entries[i].pdf_path);
            fz_document* source_document = fz_open_document(ctx, pdf_path.c_str());
            pdf_document* source = pdf_specifics(ctx, source_document);

            for (int part_page = 0; part_page < page_counts[i]; ++part_page)
                pdf_graft_page(ctx, merged, -1, source, part_page);

            fz_drop_document(ctx, source_document);
        }

        pdf_write_options options = pdf_default_write_options;
        pdf_save_document(ctx, merged, path_to_utf8(temporary).c_str(), &options);
    }
    fz_catch(ctx)
    {
        error = std::string("Cannot merge the PDFs: ") + fz_caught_message(ctx);
        pdf_drop_document(ctx, merged);
        fz_drop_context(ctx);
        return false;
    }

    pdf_drop_document(ctx, merged);
    fz_drop_context(ctx);

    if (spec.do_outline) {
        const BookmarkResult result = add_bookmarks_to_pdf(temporary, bookmarks);
        if (result != BookmarkResult::Success) {
            error = "Cannot write the PDF bookmarks, error " + std::to_string(static_cast<int>(result));
            return false;
        }
    }

    if (!MoveFileExW(temporary.wstring().c_str(), spec.output_path.wstring().c_str(), MOVEFILE_REPLACE_EXISTING)) {
        error = "Cannot replace " + path_to_utf8(spec.output_path) + ", error " + std::to_string(GetLastError());
        return false;
    }

    if (!document_info::write_bookmarks(spec.output_path, bookmarks))
        logger::error("Cannot write the .mrd file for {}", path_to_utf8(spec.output_path));

    if (progress)
        progress(total, total, "Done");

    return true;
}


#ifdef MUSICREADER_TESTS
#include "tests/book_test.cpp"
#endif
