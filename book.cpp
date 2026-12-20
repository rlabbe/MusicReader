#include "book.h"

#include <format>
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
#include "file_utils.h"
#include "fitz_utils.h"
#include "logger.h"
#include "qt_utils.h"
#include "utils.h"

namespace {

// Splits on the separator without any escaping, which is why the spec uses '|':
// Windows does not allow it in a file name.
std::vector<std::string> split_fields(const std::string& line, char separator)
{
    std::vector<std::string> fields;

    size_t start = 0;
    while (true) {
        size_t end = line.find(separator, start);
        fields.push_back(line.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos)
            return fields;
        start = end + 1;
    }
}


// Sets result from "on" or "off". Returns false for any other value.
bool parse_on_off(const std::string& value, bool& result)
{
    if (value == "on")
        result = true;
    else if (value == "off")
        result = false;
    else
        return false;

    return true;
}


// True when the path names a regular file with the .pdf extension.
bool is_pdf(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && has_extension(path, ".pdf");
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
    std::filesystem::path candidate = directory / path_from_utf8(name);

    // A file that cannot be checked is treated as a missing one, so these
    // results are not examined.
    std::error_code ignored;

    if (!candidate.extension().empty()) {
        if (!std::filesystem::is_regular_file(candidate, ignored)) {
            error = std::format("file not found: {}", path_to_utf8(candidate));
            return false;
        }

        result = candidate;
        return true;
    }

    // A file with no extension at all is taken as it is.
    if (std::filesystem::is_regular_file(candidate, ignored)) {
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
        if (!entry.is_regular_file(ignored))
            continue;

        // The spec spelling with this entry's extension. equivalent() asks the
        // volume whether that name is this entry, so its case rules decide.
        std::filesystem::path spelled = search_directory / (wanted.native() + entry.path().extension().native());
        if (!std::filesystem::equivalent(spelled, entry.path(), ignored))
            continue;

        if (is_pdf(entry.path()))
            pdfs.push_back(entry.path());
        else
            sources.push_back(entry.path());
    }

    if (iterate_error) {
        error = std::format("cannot read {}: {}", path_to_utf8(search_directory), iterate_error.message());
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
        error = std::format("'{}' matches more than one file: {}", name, names);
        return false;
    }

    if (pdfs.size() == 1) {
        result = pdfs.front();
        return true;
    }

    error = std::format("no file matches '{}'", name);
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
        error = std::format("MuseScore program not found: {}", path_to_utf8(musescore));
        return false;
    }

    int total = static_cast<int>(entries.size());
    QString program = to_qstring(musescore);

    struct Job {
        size_t entry_index;
        std::unique_ptr<QProcess> process;
        bool reported = false;
    };

    // Every job started. The signal handlers hold a pointer to their Job, and
    // unique_ptr keeps that pointer valid while the vector grows.
    std::vector<std::unique_ptr<Job>> jobs;

    size_t next_entry = 0;
    int running = 0;
    bool failed = false;

    QEventLoop loop;

    std::function<void()> start_pending;
    std::function<void(Job*, std::string)> finish_job;

    // Starts "musescore -o <pdf> <score>" and returns before it ends.
    auto start_job = [&](size_t entry_index) {
        const BookEntry& entry = entries[entry_index];

        auto job = std::make_unique<Job>();
        job->entry_index = entry_index;
        job->process = std::make_unique<QProcess>();

        Job* job_ptr = job.get();
        QProcess* process = job->process.get();
        jobs.push_back(std::move(job));

        process->setProgram(program);
        process->setArguments({"-o", to_qstring(entry.pdf_path), to_qstring(entry.score_path)});

        auto on_finished = [&, job_ptr](int exit_code, QProcess::ExitStatus status) {
            const BookEntry& finished_entry = entries[job_ptr->entry_index];
            if (status != QProcess::NormalExit || exit_code != 0 || !std::filesystem::exists(finished_entry.pdf_path)) {
                finish_job(job_ptr, std::format("MuseScore failed with exit code {} for {}", exit_code,
                                                path_to_utf8(finished_entry.score_path)));
                return;
            }
            finish_job(job_ptr, {});
        };
        QObject::connect(process, &QProcess::finished, process, on_finished);

        auto on_error = [&, job_ptr](QProcess::ProcessError process_error) {
            if (process_error != QProcess::FailedToStart)
                return;

            const BookEntry& failed_entry = entries[job_ptr->entry_index];
            finish_job(job_ptr, std::format("Cannot start {} for {}", path_to_utf8(musescore),
                                            path_to_utf8(failed_entry.score_path)));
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

    int max_parallel_exports = std::max(static_cast<int>(std::thread::hardware_concurrency()), 2);

    // Reports the entries that are next in spec order and starts the documents
    // that fit in the free slots.
    start_pending = [&]() {
        while (!failed && running < max_parallel_exports && next_entry < entries.size()) {
            size_t index = next_entry;
            const BookEntry& entry = entries[index];
            ++next_entry;

            if (!entry.convert_to_pdf) {
                progress(static_cast<int>(index), total,
                         std::format("Adding {}", path_to_utf8(entry.score_path.filename())));
                continue;
            }

            progress(static_cast<int>(index), total,
                     std::format("Exporting {}", path_to_utf8(entry.score_path.filename())));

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


// Sets the PDF path of every entry. A PDF entry is used as it is. A converted
// entry goes to the work directory, or with save_exports to the output
// directory, named after the source. The book's own path is claimed first, so
// a document with the same name cannot overwrite it.
void plan_pdf_paths(std::vector<BookEntry>& entries,
                    const std::filesystem::path& output_path,
                    const std::filesystem::path& work_directory,
                    bool save_exports)
{
    std::filesystem::path output_directory = output_path.parent_path();
    std::set<std::filesystem::path> export_paths {output_path};

    for (size_t i = 0; i < entries.size(); ++i) {
        BookEntry& entry = entries[i];
        if (!entry.convert_to_pdf) {
            entry.pdf_path = entry.score_path;
            continue;
        }

        std::filesystem::path stem = entry.score_path.stem();

        if (!save_exports) {
            entry.pdf_path = join(work_directory, stem, std::format("_{}.pdf", i + 1));
            continue;
        }

        std::filesystem::path export_path = join(output_directory, stem, ".pdf");
        for (int suffix = 2; export_paths.contains(export_path); ++suffix)
            export_path = join(output_directory, stem, std::format("_{}.pdf", suffix));

        export_paths.insert(export_path);
        entry.pdf_path = export_path;
    }
}


// Returns the files the build would replace: the book, and with save_exports
// the exported PDFs.
std::vector<std::filesystem::path>
existing_outputs(const std::filesystem::path& output_path, const std::vector<BookEntry>& entries, bool save_exports)
{
    std::vector<std::filesystem::path> existing_files;

    // A file that cannot be checked is not reported.
    std::error_code ignored;

    if (std::filesystem::exists(output_path, ignored))
        existing_files.push_back(output_path);

    if (save_exports) {
        for (const BookEntry& entry : entries) {
            if (entry.convert_to_pdf && std::filesystem::exists(entry.pdf_path, ignored))
                existing_files.push_back(entry.pdf_path);
        }
    }
    return existing_files;
}


// Copies the pages of every entry's PDF into a new document saved at
// output_path, and adds a bookmark at the first page of each entry. Pages are
// counted while they are copied, so each PDF is opened once.
bool merge_pdfs(const std::vector<BookEntry>& entries,
                const std::filesystem::path& output_path,
                std::vector<Bookmark>& bookmarks,
                std::string& error)
{
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_UNLIMITED);
    if (!ctx) {
        error = "Cannot create the mupdf context";
        return false;
    }

    pdf_document* merged = nullptr;
    fz_try(ctx)
    {
        fz_register_document_handlers(ctx);
        merged = pdf_create_document(ctx);

        int first_page = 1;
        for (const BookEntry& entry : entries) {
            std::string pdf_path = path_to_utf8(entry.pdf_path);
            fz_document* source_document = fz_open_document(ctx, pdf_path.c_str());
            pdf_document* source = pdf_specifics(ctx, source_document);
            int page_count = fz_count_pages(ctx, source_document);

            for (int page = 0; page < page_count; ++page)
                pdf_graft_page(ctx, merged, -1, source, page);

            fz_drop_document(ctx, source_document);

            bookmarks.emplace_back(entry.bookmark_text, first_page);
            first_page += page_count;
        }

        pdf_write_options options = pdf_default_write_options;
        pdf_save_document(ctx, merged, path_to_utf8(output_path).c_str(), &options);
    }
    fz_catch(ctx)
    {
        error = std::format("Cannot merge the PDFs: {}", fz_caught_message(ctx));
        pdf_drop_document(ctx, merged);
        fz_drop_context(ctx);
        return false;
    }

    pdf_drop_document(ctx, merged);
    fz_drop_context(ctx);
    return true;
}

} // namespace


bool parse_book_spec(const std::filesystem::path& spec_file, BookSpec& spec, std::string& error)
{
    spec = BookSpec {};
    spec.source_path = spec_file;

    std::ifstream file(spec_file);
    if (!file.is_open()) {
        error = std::format("Cannot open {}", path_to_utf8(spec_file));
        return false;
    }

    std::filesystem::path directory = spec_file.parent_path();
    std::string output_name;

    std::string line;
    int line_number = 0;
    while (std::getline(file, line)) {
        ++line_number;
        line = trim(line);
        if (line.empty() || line.front() == '#')
            continue;

        size_t equals = line.find('=');
        if (equals != std::string::npos) {
            std::string key = trim(line.substr(0, equals));
            std::string value = trim(line.substr(equals + 1));

            if (key == "output") {
                output_name = value;
            } else if (key == "outline") {
                if (!parse_on_off(value, spec.do_outline)) {
                    error = std::format("line {}: outline must be on or off, not '{}'", line_number, value);
                    return false;
                }
            } else if (key == "toc") {
                if (!parse_on_off(value, spec.has_toc)) {
                    error = std::format("line {}: toc must be on or off, not '{}'", line_number, value);
                    return false;
                }
            } else if (key == "toc_title") {
                spec.toc_title = value;
            } else {
                error = std::format("line {}: unknown setting '{}'", line_number, key);
                return false;
            }
            continue;
        }

        std::vector<std::string> fields = split_fields(line, '|');

        std::string name = trim(fields[0]);
        if (name.empty()) {
            error = std::format("line {}: no file name", line_number);
            return false;
        }

        BookEntry entry;
        std::string resolve_error;
        if (!resolve_document_path(directory, name, entry.score_path, resolve_error)) {
            error = std::format("line {}: {}", line_number, resolve_error);
            return false;
        }

        entry.convert_to_pdf = !is_pdf(entry.score_path);

        if (fields.size() > 1)
            entry.bookmark_text = trim(fields[1]);
        if (entry.bookmark_text.empty())
            entry.bookmark_text = path_to_utf8(entry.score_path.stem());

        if (fields.size() > 2)
            entry.toc_text = trim(fields[2]);
        if (entry.toc_text.empty())
            entry.toc_text = entry.bookmark_text;

        spec.entries.push_back(entry);
    }

    if (spec.entries.empty()) {
        error = std::format("No documents in {}", path_to_utf8(spec_file));
        return false;
    }

    if (output_name.empty()) {
        spec.output_path = spec_file;
        spec.output_path.replace_extension(".pdf");
    } else {
        spec.output_path = directory / path_from_utf8(output_name);
    }
    return true;
}


bool build_book(const BookSpec& spec,
                const std::filesystem::path& musescore,
                bool save_exports,
                const BookConfirmFn& confirm_overwrite,
                const BookProgressFn& progress,
                std::string& error)
{
    // Callers must always pass both callbacks; an empty one is a bug in the caller.
    if (!confirm_overwrite || !progress) {
        error = std::format("build_book called without a callback:{}{}", confirm_overwrite ? "" : " confirm_overwrite",
                            progress ? "" : " progress");
        return false;
    }

    int total = static_cast<int>(spec.entries.size());
    if (total == 0) {
        error = "The book has no documents";
        return false;
    }

    // Converted scores go to the temp directory, never next to the sources.
    std::error_code directory_error;
    std::filesystem::path work_directory = std::filesystem::temp_directory_path(directory_error) / "MusicReaderBook";
    if (directory_error) {
        error = "Cannot find the temporary directory";
        return false;
    }
    std::filesystem::create_directories(work_directory, directory_error);
    if (directory_error) {
        error = std::format("Cannot create {}: {}", path_to_utf8(work_directory), directory_error.message());
        return false;
    }

    std::vector<BookEntry> entries = spec.entries;
    plan_pdf_paths(entries, spec.output_path, work_directory, save_exports);

    // Every temporary file the build creates is removed whatever the result.
    // Saved exports are files the user asked for, so they are not temporary.
    TemporaryFiles temporary_files;
    for (const BookEntry& entry : entries) {
        if (entry.convert_to_pdf && !save_exports)
            temporary_files.paths.push_back(entry.pdf_path);
    }

    std::vector<std::filesystem::path> existing_files = existing_outputs(spec.output_path, entries, save_exports);
    if (!existing_files.empty() && !confirm_overwrite(existing_files)) {
        error = "Overwrite declined";
        return false;
    }

    if (!export_entries(musescore, entries, progress, error))
        return false;

    if (spec.has_toc)
        logger::warning("The table of contents is not built yet, creating the book without it");

    progress(total, total, "Merging");

    // Written next to the output and renamed over it at the end, so a failure
    // leaves the previous book in place.
    std::filesystem::path temporary = spec.output_path;
    temporary.replace_extension(".tmp.pdf");
    temporary_files.paths.push_back(temporary);

    std::vector<Bookmark> bookmarks;
    if (!merge_pdfs(entries, temporary, bookmarks, error))
        return false;

    if (spec.do_outline) {
        BookmarkResult result = add_bookmarks_to_pdf(temporary, bookmarks);
        if (result != BookmarkResult::Success) {
            error = std::format("Cannot write the PDF bookmarks, error {}", static_cast<int>(result));
            return false;
        }
    }

    std::error_code rename_error;
    std::filesystem::rename(temporary, spec.output_path, rename_error);
    if (rename_error) {
        error = std::format("Cannot replace {}: {}", path_to_utf8(spec.output_path), rename_error.message());
        return false;
    }

    if (!document_info::write_bookmarks(spec.output_path, bookmarks))
        logger::error("Cannot write the .mrd file for {}", path_to_utf8(spec.output_path));

    progress(total, total, "Done");

    return true;
}


#ifdef MUSICREADER_TESTS
#include "tests/book_test.cpp"
#endif
