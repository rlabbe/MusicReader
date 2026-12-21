#include "book.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <memory>
#include <random>
#include <set>
#include <string_view>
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

// Splits on the separator without any escaping, which is why the .mrb uses '|':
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


// True when the path has the extension of a file a book can hold: a score or a
// PDF. Every check of what a document may be goes through this.
bool is_document(const std::filesystem::path& path)
{
    return is_score(path) || has_extension(path, ".pdf");
}


// Resolves the name of a document to a file in directory.
//
// A name written with a score or PDF extension is taken as written. A bare name
// matches a score or PDF with that stem, which is how "one" finds one.mscz,
// one.musicxml or one.pdf. Two scores with the same stem are ambiguous and
// reported as an error.
bool resolve_document_path(const std::filesystem::path& directory,
                           const std::string& name,
                           std::filesystem::path& result,
                           std::string& error)
{
    std::filesystem::path candidate = directory / path_from_utf8(name);

    // A file that cannot be checked is treated as a missing one, so these
    // results are not examined.
    std::error_code ignored;

    // Only a score or PDF extension counts, so a dot inside a bare name, as in
    // "Op. 17", does not make it look like a name with an extension.
    if (is_document(candidate)) {
        if (!std::filesystem::is_regular_file(candidate, ignored)) {
            error = std::format("file not found: {}", path_to_utf8(candidate));
            return false;
        }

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
        if (!entry.is_regular_file(ignored) || !is_document(entry.path()))
            continue;

        // The .mrb spelling with this entry's extension. equivalent() asks the
        // volume whether that name is this entry, so its case rules decide.
        std::filesystem::path spelled = search_directory / (wanted.native() + entry.path().extension().native());
        if (!std::filesystem::equivalent(spelled, entry.path(), ignored))
            continue;

        if (is_score(entry.path()))
            sources.push_back(entry.path());
        else
            pdfs.push_back(entry.path());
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
// entry in .mrb order.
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
    // A book made only of PDFs needs no MuseScore.
    bool converts = std::ranges::any_of(entries, &BookEntry::convert_to_pdf);
    if (converts && !std::filesystem::exists(musescore)) {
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

    // Reports the entries that are next in .mrb order and starts the documents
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


// One file the build writes into the book's directory.
struct Output {
    std::filesystem::path path;
    bool existed = false;   // the build replaces a file that is already there
    bool updated = false;   // the build changes the file rather than replacing it
    bool backed_up = false; // that file was renamed or, when updated, copied to its .bak file
};


// Picks a name for the directory the converted scores go to, a subdirectory of
// the book's directory that does not exist yet. The name ends in a random
// number, so it never collides with a directory of the user's. Converted
// scores never go next to the sources.
std::filesystem::path new_work_directory_path(const std::filesystem::path& output_path)
{
    std::random_device random;
    std::error_code ignored;
    std::filesystem::path path;
    do
        path = output_path.parent_path() / std::format("MusicReaderBook-{:08x}", random());
    while (std::filesystem::exists(path, ignored));
    return path;
}


// The file an output is renamed to while the build writes its new version.
std::filesystem::path backup_path(const std::filesystem::path& path)
{
    return join(path.parent_path(), path.filename(), ".bak");
}


// The journal holds the path of the book on its first line and the directory
// of the converted scores on its second. It exists while a build runs, and
// stays behind when the build is interrupted or leaves .bak files it could not
// delete, so the next start can find them. It is beside MusicReader.config, so
// it is found without knowing which book was built.
const std::filesystem::path journal_path("MusicReader.book.journal");


bool write_journal(const std::filesystem::path& book_path, const std::filesystem::path& work_directory)
{
    std::ofstream file(journal_path, std::ios::binary | std::ios::trunc);
    file << path_to_utf8(book_path) << '\n' << path_to_utf8(work_directory) << '\n';
    file.close();
    return !file.fail();
}


// Returns false when there is no journal or it holds no book path.
bool read_journal(std::filesystem::path& book_path, std::filesystem::path& work_directory)
{
    std::ifstream file(journal_path, std::ios::binary);
    if (!file.is_open())
        return false;

    std::string line;
    std::getline(file, line);
    book_path = path_from_utf8(line);
    std::getline(file, line);
    work_directory = path_from_utf8(line);
    return !book_path.empty();
}


// Plans every file the build writes into the book's directory: the book, and
// with save_exports a PDF for every converted score, named after the score.
// Sets the PDF path of every entry: a PDF entry is used as it is, a converted
// one is its output with save_exports, otherwise a file in work_directory.
std::vector<Output> plan_outputs(const std::filesystem::path& output_path,
                                 std::vector<BookEntry>& entries,
                                 const std::filesystem::path& work_directory,
                                 bool save_exports)
{
    // The .mrd holds data that cannot be rebuilt, such as page breaks, and only
    // its bookmarks are rewritten.
    std::vector<Output> outputs {
        {.path = output_path},
        {.path = document_info::path_for(output_path), .updated = true}
    };

    // The book and its .mrd are claimed first, so a score with the same name
    // cannot overwrite them. Names are compared without case, because on a
    // filesystem that ignores case "One.pdf" and "one.pdf" are the same file.
    std::filesystem::path output_directory = output_path.parent_path();
    auto key = [](const std::filesystem::path& path) {
        return to_lower(path_to_utf8(path));
    };
    std::set<std::string> export_paths {key(output_path), key(document_info::path_for(output_path))};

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
        for (int suffix = 2; export_paths.contains(key(export_path)); ++suffix)
            export_path = join(output_directory, stem, std::format("_{}.pdf", suffix));

        export_paths.insert(key(export_path));
        entry.pdf_path = export_path;
        outputs.push_back({.path = export_path});
    }

    // A file that cannot be checked is taken as missing.
    std::error_code ignored;
    for (Output& output : outputs)
        output.existed = std::filesystem::exists(output.path, ignored);

    return outputs;
}


// Renames every output that is already there to its .bak file, or copies it
// when the build updates it. Stops at the first failure.
bool back_up_outputs(std::vector<Output>& outputs, std::string& error)
{
    for (Output& output : outputs) {
        if (!output.existed)
            continue;

        std::error_code backup_error;
        if (output.updated)
            std::filesystem::copy_file(output.path, backup_path(output.path),
                                       std::filesystem::copy_options::overwrite_existing, backup_error);
        else
            std::filesystem::rename(output.path, backup_path(output.path), backup_error);
        if (backup_error) {
            error = std::format("Cannot back up {}: {}", path_to_utf8(output.path), backup_error.message());
            return false;
        }
        output.backed_up = true;
    }
    return true;
}


// Renames every .bak file back to its output, and deletes the outputs that
// were not there before the build. Returns false when a file could not be
// put back.
bool restore_outputs(const std::vector<Output>& outputs)
{
    bool restored = true;
    for (const Output& output : outputs) {
        // An output that was there but not renamed yet is still the old file.
        std::error_code error;
        if (output.backed_up)
            std::filesystem::rename(backup_path(output.path), output.path, error);
        else if (!output.existed)
            std::filesystem::remove(output.path, error);

        if (error) {
            logger::error("Cannot restore {}: {}", path_to_utf8(output.path), error.message());
            restored = false;
        }
    }
    return restored;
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


// Converts the scores, merges every PDF into the book and adds the outline.
bool write_book(const MRBSpecification& mrb,
                const std::filesystem::path& musescore,
                const std::vector<BookEntry>& entries,
                const BookProgressFn& progress,
                std::vector<Bookmark>& bookmarks,
                std::string& error)
{
    if (!export_entries(musescore, entries, progress, error))
        return false;

    int total = static_cast<int>(entries.size());
    progress(total, total, "Merging");

    if (!merge_pdfs(entries, mrb.book_path, bookmarks, error))
        return false;

    // Without an outline the book has no bookmarks at all. Any left for the
    // .mrd would be loaded into the PDF the next time it is reloaded.
    if (!mrb.do_outline) {
        bookmarks.clear();
        return true;
    }

    BookmarkResult result = add_bookmarks_to_pdf(mrb.book_path, bookmarks);
    if (result != BookmarkResult::Success) {
        error = std::format("Cannot write the PDF bookmarks, error {}", static_cast<int>(result));
        return false;
    }
    return true;
}


// Writes the bookmarks into the book's .mrd and keeps its other sections. No
// bookmarks removes the ones the .mrd has.
bool write_mrd(const std::filesystem::path& book_path, const std::vector<Bookmark>& bookmarks, std::string& error)
{
    if (document_info::write_bookmarks(book_path, bookmarks))
        return true;

    error = std::format("Cannot write {}", path_to_utf8(document_info::path_for(book_path)));
    return false;
}

} // namespace


bool read_mrb(const std::filesystem::path& mrb_path, MRBSpecification& mrb, std::string& error)
{
    error = "";
    mrb = MRBSpecification {};
    mrb.mrb_path = mrb_path;

    std::ifstream file(mrb_path);
    if (!file.is_open()) {
        error = std::format("Cannot open {}", path_to_utf8(mrb_path));
        return false;
    }

    std::filesystem::path directory = mrb_path.parent_path();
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
                if (!parse_on_off(value, mrb.do_outline)) {
                    error = std::format("line {}: outline must be on or off, not '{}'", line_number, value);
                    return false;
                }
            } else {
                error = std::format("line {}: unknown setting '{}'", line_number, key);
                return false;
            }
            continue;
        }

        std::vector<std::string> fields = split_fields(line, '|');
        if (fields.size() > 2) {
            error = std::format("line {}: a document has only a file name and a bookmark", line_number);
            return false;
        }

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

        mrb.entries.push_back(entry);
    }

    if (mrb.entries.empty()) {
        error = std::format("No documents in {}", path_to_utf8(mrb_path));
        return false;
    }

    if (output_name.empty()) {
        mrb.book_path = mrb_path;
        mrb.book_path.replace_extension(".pdf");
    } else {
        mrb.book_path = directory / path_from_utf8(output_name);
    }
    return true;
}


bool build_book(const MRBSpecification& mrb,
                const std::filesystem::path& musescore,
                bool save_exports,
                const BookConfirmFn& confirm_overwrite,
                const BookProgressFn& progress,
                std::vector<std::filesystem::path>& saved_exports,
                std::string& error)
{
    error = "";

    // Callers must always pass both callbacks; an empty one is a bug in the caller.
    if (!confirm_overwrite || !progress) {
        error = std::format("build_book called without a callback:{}{}", confirm_overwrite ? "" : " confirm_overwrite",
                            progress ? "" : " progress");
        return false;
    }

    int total = static_cast<int>(mrb.entries.size());
    if (total == 0) {
        error = "The book has no documents";
        return false;
    }

    std::filesystem::path work_directory = new_work_directory_path(mrb.book_path);
    std::vector<BookEntry> entries = mrb.entries;
    std::vector<Output> outputs = plan_outputs(mrb.book_path, entries, work_directory, save_exports);

    std::vector<std::filesystem::path> existing_files;
    for (const Output& output : outputs) {
        if (output.existed && !output.updated)
            existing_files.push_back(output.path);
    }
    if (!existing_files.empty() && !confirm_overwrite(existing_files)) {
        error = "Overwrite declined";
        return false;
    }

    // Deleted whatever the result, in this order, so the work directory is
    // empty when it is deleted.
    TemporaryFiles temporary_files;
    for (const BookEntry& entry : entries) {
        if (entry.convert_to_pdf && !save_exports)
            temporary_files.paths.push_back(entry.pdf_path);
    }
    temporary_files.paths.push_back(journal_path);

    // create_directory returns false when the directory already exists, so a
    // directory of the user's is never used.
    std::error_code directory_error;
    if (!std::filesystem::create_directory(work_directory, directory_error)) {
        error = std::format("Cannot create {}: {}", path_to_utf8(work_directory), directory_error.message());
        return false;
    }
    temporary_files.paths.push_back(work_directory);

    if (!write_journal(mrb.book_path, work_directory)) {
        error = std::format("Cannot write {}", path_to_utf8(journal_path));
        return false;
    }

    // The files already there are renamed to .bak files and the new ones are
    // written in their place. On a failure the .bak files are renamed back.
    std::vector<Bookmark> bookmarks;
    if (!back_up_outputs(outputs, error) || !write_book(mrb, musescore, entries, progress, bookmarks, error) ||
        !write_mrd(mrb.book_path, bookmarks, error)) {
        if (!restore_outputs(outputs)) {
            // Kept, so the next start offers to delete the .bak files.
            std::erase(temporary_files.paths, journal_path);
            error += ". Not every file could be put back, see the .bak files";
        }
        return false;
    }

    for (const Output& output : outputs) {
        std::error_code remove_error;
        if (output.backed_up)
            std::filesystem::remove(backup_path(output.path), remove_error);
        if (remove_error) {
            // Kept, so the next start offers to delete the .bak file.
            std::erase(temporary_files.paths, journal_path);
            logger::warning("Cannot delete {}: {}", path_to_utf8(backup_path(output.path)), remove_error.message());
        }
    }

    if (save_exports) {
        for (const BookEntry& entry : entries) {
            if (entry.convert_to_pdf)
                saved_exports.push_back(entry.pdf_path);
        }
    }

    progress(total, total, "Done");
    return true;
}


bool find_unfinished_build(std::filesystem::path& book_path, std::vector<std::filesystem::path>& leftover_files)
{
    std::filesystem::path work_directory;
    if (!read_journal(book_path, work_directory))
        return false;

    // A directory or file that cannot be read is skipped.
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(book_path.parent_path(), ignored)) {
        if (entry.is_regular_file(ignored) && has_extension(entry.path(), ".bak"))
            leftover_files.push_back(entry.path());
    }
    return true;
}


void clear_unfinished_build(bool delete_leftover_files)
{
    std::filesystem::path book_path;
    std::vector<std::filesystem::path> leftover_files;
    if (find_unfinished_build(book_path, leftover_files)) {
        logger::warning("The last build of {} did not finish", path_to_utf8(book_path));

        if (delete_leftover_files) {
            for (const std::filesystem::path& file : leftover_files) {
                std::error_code error;
                std::filesystem::remove(file, error);
                if (error)
                    logger::error("Cannot delete {}: {}", path_to_utf8(file), error.message());
                else
                    logger::info("Deleted {}", path_to_utf8(file));
            }
        }

        // Holds the converted scores the build left behind. The build created
        // it with a name of its own, so nothing of the user's is in it.
        std::filesystem::path work_directory;
        read_journal(book_path, work_directory);
        std::error_code error;
        if (!work_directory.empty())
            std::filesystem::remove_all(work_directory, error);
        if (error)
            logger::error("Cannot delete {}: {}", path_to_utf8(work_directory), error.message());
    }

    // Deleted even when it holds no book path, so a journal that cannot be
    // read is never reported again.
    std::error_code error;
    std::filesystem::remove(journal_path, error);
    if (error)
        logger::error("Cannot delete {}: {}", path_to_utf8(journal_path), error.message());
}


#ifdef MUSICREADER_TESTS
#include "tests/book_test.cpp"
#endif
