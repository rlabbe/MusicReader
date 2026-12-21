#include "mrb_file.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <string_view>

#include "file_utils.h"
#include "utils.h"

namespace {

// The settings of a .mrb file.
constexpr std::string_view setting_names[] = {"book_filename", "outline"};


// True when line is a setting: a setting name, optional spaces, then '='. Sets
// key to the setting name and value_pos to the first character after '='.
bool find_setting(const std::string& line, std::string_view& key, size_t& value_pos)
{
    for (auto name : setting_names) {
        if (!line.starts_with(name))
            continue;

        auto equals = line.find_first_not_of(" \t", name.size());
        if (equals != std::string::npos && line[equals] == '=') {
            key = name;
            value_pos = equals + 1;
            return true;
        }
    }
    return false;
}


// Reads one value of a .mrb line, starting at pos: a file name, bookmark text
// or the value of book_filename. A quoted value runs to its closing quote, with
// "" standing for one quote. An unquoted value runs to the next '|' or the end
// of the line, and is trimmed. Leaves pos at the '|' after the value, or at the
// end of the line. Returns false and sets error for a missing closing quote or
// for text after it.
bool read_value(const std::string& line, size_t& pos, std::string& value, std::string& error)
{
    // Skip the spaces before the value.
    pos = std::min(line.find_first_not_of(" \t", pos), line.size());

    // Unquoted: everything up to the next '|' belongs to the value.
    if (pos == line.size() || line[pos] != '"') {
        auto end = std::min(line.find('|', pos), line.size());
        value = trim(line.substr(pos, end - pos));
        pos = end;
        return true;
    }

    // Quoted: copy characters after the opening quote until a lone quote.
    // A doubled quote is copied as one quote.
    value.clear();
    for (++pos;; ++pos) {
        if (pos == line.size()) {
            error = "missing closing quote";
            return false;
        }
        if (line[pos] == '"') {
            if (pos + 1 == line.size() || line[pos + 1] != '"')
                break;
            ++pos;
        }
        value += line[pos];
    }

    // After the closing quote only spaces may come before the '|' or the end
    // of the line.
    pos = std::min(line.find_first_not_of(" \t", pos + 1), line.size());
    if (pos != line.size() && line[pos] != '|') {
        error = "text after closing quote";
        return false;
    }
    return true;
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
    auto file_name = path_from_utf8(name);
    if (file_name != file_name.filename()) {
        error = std::format("'{}' is not a file name: a book holds only documents in its own directory", name);
        return false;
    }

    std::filesystem::path candidate = directory / file_name;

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

    auto search_directory = directory.empty() ? std::filesystem::path(".") : directory;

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
        std::filesystem::path spelled = search_directory / (file_name.native() + entry.path().extension().native());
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
    std::string book_filename;

    std::string line;
    int line_number = 0;
    while (std::getline(file, line)) {
        ++line_number;
        line = trim(line);
        if (line.empty() || line.front() == '#')
            continue;

        std::string value_error;
        std::string_view key;
        size_t pos = 0;
        if (find_setting(line, key, pos)) {
            if (key == "book_filename") {
                if (!read_value(line, pos, book_filename, value_error)) {
                    error = std::format("line {}: {}", line_number, value_error);
                    return false;
                }
                if (pos != line.size()) {
                    error = std::format("line {}: a book_filename that contains | must be quoted", line_number);
                    return false;
                }
            } else {
                auto value = trim(line.substr(pos));
                if (!parse_on_off(value, mrb.do_outline)) {
                    error = std::format("line {}: outline must be on or off, not '{}'", line_number, value);
                    return false;
                }
            }
            continue;
        }

        std::string name;
        std::string bookmark;
        bool values_read = read_value(line, pos, name, value_error);
        if (values_read && pos != line.size())
            values_read = read_value(line, ++pos, bookmark, value_error);
        if (!values_read) {
            error = std::format("line {}: {}", line_number, value_error);
            return false;
        }
        if (pos != line.size()) {
            error = std::format("line {}: a document has only a file name and a bookmark", line_number);
            return false;
        }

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

        entry.bookmark_text = bookmark;
        if (entry.bookmark_text.empty())
            entry.bookmark_text = path_to_utf8(entry.score_path.stem());

        mrb.entries.push_back(entry);
    }

    if (mrb.entries.empty()) {
        error = std::format("No documents in {}", path_to_utf8(mrb_path));
        return false;
    }

    if (book_filename.empty()) {
        mrb.book_path = mrb_path;
        mrb.book_path.replace_extension(".pdf");
        return true;
    }

    auto book_name = path_from_utf8(book_filename);
    if (book_name != book_name.filename()) {
        error = std::format("book_filename '{}' is not a file name: directories are not supported", book_filename);
        return false;
    }
    mrb.book_path = directory / book_name;
    return true;
}


#ifdef MUSICREADER_TESTS
#include "tests/mrb_file_test.cpp"
#endif
