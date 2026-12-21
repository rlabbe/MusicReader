#include "config_file.h"
#include <fstream>
#include <sstream>
#include <cstdlib>
#include <iostream>
#include <set>

#include "logger.h"
#include "exception_logger.h"
#include "utils.h"

namespace fs = std::filesystem;


using json = nlohmann::json;


// Helper functions to convert enums to strings
static std::string theme_to_string(Theme theme)
{
    switch (theme) {
        case Theme::Dark: return "dark";
        case Theme::Light: return "light";
        default: return "dark";
    }
}


static bool string_to_theme(const std::string& str, Theme& theme)
{
    if (str == "dark") {
        theme = Theme::Dark;
        return true;
    } else if (str == "light") {
        theme = Theme::Light;
        return true;
    }
    return false;
}


static std::string log_level_to_string(LogLevel level)
{
    switch (level) {
        case LogLevel::Normal: return "normal";
        case LogLevel::Diagnostic: return "diagnostic";
        case LogLevel::Trace: return "trace";
        case LogLevel::DebugAndTrace: return "debug_and_trace";
        default: return "normal";
    }
}


static bool string_to_log_level(const std::string& str, LogLevel& level)
{
    if (str == "normal") {
        level = LogLevel::Normal;
        return true;
    } else if (str == "diagnostic") {
        level = LogLevel::Diagnostic;
        return true;

    } else if (str == "trace") {
        level = LogLevel::Trace;
        return true;
    } else if (str == "debug_and_trace") {
        level = LogLevel::DebugAndTrace;
        return true;
    }
    return false;
}


// Constructor
ConfigFile::ConfigFile()
    : filename_("MusicReader.config")
    , save_operation_enabled_(true)
{
    set_defaults();
    read(true);
}


// Method to read configuration from file with improved error handling
void ConfigFile::read(bool reset_on_error)
{
    bool valid_file = false; // Flag to indicate successful parsing
    json j;

    // std::cout << "Reading config file: " << filename_.string() << std::endl;
    std::ifstream infile(filename_);
    if (!infile.is_open()) {
        logger::error("Config file not found: " + path_to_utf8(filename_));
        goto CLEANUP;
    }

    try {
        infile >> j;
    } catch (const json::parse_error& e) {
        logger::error("JSON parse error: " + std::string(e.what()));
        goto CLEANUP;
    }

    infile.close();

    // Begin parsing each key with specific error checks
    // file_version
    if (j.contains("file_version") && j["file_version"].is_number_integer()) {
        file_version_ = j["file_version"].get<int>();
    } else {
        logger::error("Invalid or missing 'file_version'");
        goto CLEANUP;
    }

    if (j.contains("restore_window_position") && j["restore_window_position"].is_boolean())
        restore_window_position_ = j["restore_window_position"].get<bool>();
    else
        logger::error("Invalid or missing 'restore_window_position'");

    if (j.contains("restore_documents") && j["restore_documents"].is_boolean())
        restore_documents_ = j["restore_documents"].get<bool>();
    else
        logger::error("Invalid or missing 'restore_documents'");

    if (j.contains("zoom_to_content") && j["zoom_to_content"].is_boolean())
        zoom_to_content_ = j["zoom_to_content"].get<bool>();
    else
        logger::error("Invalid or missing 'zoom_to_content'");

    if (j.contains("show_status_bar") && j["show_status_bar"].is_boolean())
        show_status_bar_ = j["show_status_bar"].get<bool>();
    else
        logger::error("Invalid or missing 'show_status_bar'");

    if (j.contains("dev_mode") && j["dev_mode"].is_boolean())
        dev_mode_ = j["dev_mode"].get<bool>();

    if (j.contains("show_toolbar") && j["show_toolbar"].is_boolean())
        show_toolbar_ = j["show_toolbar"].get<bool>();
    else
        logger::error("Invalid or missing 'show_toolbar'");

    if (j.contains("show_menu") && j["show_menu"].is_boolean())
        show_menu_ = j["show_menu"].get<bool>();
    else
        logger::error("Invalid or missing 'show_menu'");

    if (j.contains("horiz_tabs") && j["horiz_tabs"].is_boolean())
        horiz_tabs_ = j["horiz_tabs"].get<bool>();
    else
        logger::error("Invalid or missing 'horiz_tabs'");

    if (j.contains("allow_file_delete") && j["allow_file_delete"].is_boolean())
        allow_file_delete_ = j["allow_file_delete"].get<bool>();
    else
        logger::error("Invalid or missing 'allow_file_delete'");

    if (j.contains("tour_has_run") && j["tour_has_run"].is_boolean())
        tour_has_run_ = j["tour_has_run"].get<bool>();
    else
        logger::error("Invalid or missing 'tour_has_run'");

    if (j.contains("append_to_log") && j["append_to_log"].is_boolean())
        append_to_log_ = j["append_to_log"].get<bool>();
    else
        logger::error("Invalid or missing 'append_to_log'");

    // Absent in config files written before the MuseScore export existed; the
    // defaults from set_defaults() stand, and no error is logged.
    if (j.contains("musescore_export_overwrite") && j["musescore_export_overwrite"].is_boolean())
        musescore_export_overwrite_ = j["musescore_export_overwrite"].get<bool>();

    if (j.contains("musescore_export_open_after") && j["musescore_export_open_after"].is_boolean())
        musescore_export_open_after_ = j["musescore_export_open_after"].get<bool>();

    if (j.contains("musescore_path") && j["musescore_path"].is_string())
        musescore_path_ = canonical_path(path_from_utf8(j["musescore_path"].get<std::string>()));

    if (j.contains("book_save_exports") && j["book_save_exports"].is_boolean())
        book_save_exports_ = j["book_save_exports"].get<bool>();

    // developer only
    if (j.contains("dev_trace_while_debug_logging"))
        trace_while_debug_logging_ = j["dev_trace_while_debug_logging"].get<bool>();
    else
        trace_while_debug_logging_ = true;

    if (j.contains("dev_debug_annotations"))
        debug_annotations_ = j["dev_debug_annotations"].get<bool>();
    else
        debug_annotations_ = false;

    if (j.contains("open_documents") && j["open_documents"].is_array()) {
        open_documents_.clear();
        int default_tab_order = 0;
        for (const auto& doc : j["open_documents"]) {
            if (doc.contains("filename") && doc["filename"].is_string() && doc.contains("page") &&
                doc["page"].is_number_integer() && doc.contains("page_count") &&
                doc["page_count"].is_number_integer()) {

                OpenDocument od;
                od.filename = canonical_path(path_from_utf8(doc["filename"].get<std::string>()));
                od.page = doc["page"].get<int>();
                od.page_count = doc["page_count"].get<int>();

                if (doc.contains("access_order") && doc["access_order"].is_number_integer())
                    od.access_order = doc["access_order"].get<int>();
                else
                    od.access_order = -1; // Mark as needs assignment

                // Handle tab_order for backward compatibility
                if (doc.contains("tab_order") && doc["tab_order"].is_number_integer())
                    od.tab_order = doc["tab_order"].get<int>();
                else
                    od.tab_order = default_tab_order++; // Use array position if missing

                if (file_exists(od.filename))
                    open_documents_.push_back(od);
            } else {
                logger::error("Invalid entry in 'open_documents'");
                goto CLEANUP;
            }
        }

        // Fix any missing or duplicate access_order values
        std::set<int> used_orders;
        int max_order = 0;

        // First pass: collect valid orders
        for (const auto& doc : open_documents_) {
            if (doc.access_order > 0) {
                used_orders.insert(doc.access_order);
                max_order = std::max(max_order, doc.access_order);
            }
        }

        // Second pass: assign unique orders to missing/invalid ones
        for (auto& doc : open_documents_) {
            if (doc.access_order <= 0 || used_orders.count(doc.access_order) > 1) {
                ++max_order;
                doc.access_order = max_order;
                used_orders.insert(max_order);
            }
        }

        // Fix any missing or duplicate tab_order values
        std::set<int> used_tab_orders;
        int max_tab_order = -1;

        // First pass: collect valid tab orders
        for (const auto& doc : open_documents_) {
            if (doc.tab_order >= 0) {
                used_tab_orders.insert(doc.tab_order);
                max_tab_order = std::max(max_tab_order, doc.tab_order);
            }
        }

        // Second pass: assign unique tab orders to missing/invalid ones
        for (auto& doc : open_documents_) {
            if (doc.tab_order < 0 || used_tab_orders.count(doc.tab_order) > 1) {
                ++max_tab_order;
                doc.tab_order = max_tab_order;
                used_tab_orders.insert(max_tab_order);
            }
        }
    } else {
        logger::error("Invalid or missing 'open_documents'");
        open_documents_.clear();
    }

    if (j.contains("recent_documents") && j["recent_documents"].is_array()) {
        recent_documents_.clear();
        for (const auto& path : j["recent_documents"]) {
            if (path.is_string()) {
                auto recent = canonical_path(path_from_utf8(path.get<std::string>()));
                if (file_exists(recent))
                    recent_documents_.push_back(std::move(recent));
            } else {
                logger::error("Invalid entry in 'recent_documents'");
                goto CLEANUP;
            }
        }
    } else
        logger::error("Invalid or missing 'recent_documents'");


    app_size_ = {0, 0, 1280, 1024};
    if (j.contains("app_size") && j["app_size"].is_array() && j["app_size"].size() == 4) {
        bool valid = true;
        std::array<int, 4> size = {};
        for (int i = 0; valid && i < 4; ++i) {
            auto x = j["app_size"][i];
            if (x.is_number_integer())
                size[i] = x.get<int>();
            else
                valid = false;
        }
        if (valid)
            app_size_ = size;
        else
            logger::error("Invalid entries in 'app_size'");
    } else
        logger::info("Invalid or missing 'app_size'");

    dev_dialog_size_ = {0, 0, 0, 0};
    if (j.contains("dev_dialog_size") && j["dev_dialog_size"].is_array() && j["dev_dialog_size"].size() == 4) {
        bool valid = true;
        std::array<int, 4> size = {};
        for (int i = 0; valid && i < 4; ++i) {
            auto x = j["dev_dialog_size"][i];
            if (x.is_number_integer())
                size[i] = x.get<int>();
            else
                valid = false;
        }
        if (valid)
            dev_dialog_size_ = size;
        else
            logger::error("Invalid entries in 'dev_dialog_size_'");
    } else
        logger::info("Invalid or missing 'dev_dialog_size_'");

    if (j.contains("toolbar_location") && j["toolbar_location"].is_number_integer()) {
        int toolbar_location = j["toolbar_location"].get<int>();
        if (toolbar_location < 1 || toolbar_location > 4) {
            logger::error("Invalid value for 'toolbar_location': " + std::to_string(toolbar_location));
            toolbar_location = (int)ToolbarLocation::Left;
        } else
            toolbar_location_ = (ToolbarLocation)toolbar_location;
    } else {
        logger::error("Invalid or missing 'toolbar_location'");
    }

    if (j.contains("page_location") && j["page_location"].is_number_integer()) {
        int page_location = j["page_location"].get<int>();
        if (page_location < 0 || page_location > 1)
            logger::error("Invalid value for 'page_location': " + std::to_string(page_location));
        else
            page_location_ = (PageLocation)page_location;
    } else
        logger::error("Invalid or missing 'page_location'");

    if (j.contains("page_vertical_location") && j["page_vertical_location"].is_number_integer()) {
        int loc_int = j["page_vertical_location"].get<int>();
        if (loc_int < 0 || loc_int > 1)
            logger::error("Invalid value for 'page_vertical_location': " + std::to_string(loc_int));
        else
            page_vertical_location_ = (PageVerticalLocation)loc_int;
    } else
        logger::info("Invalid or missing 'page_vertical_location'");

    if (j.contains("page_view_count") && j["page_view_count"].is_number_integer())
        page_view_count_ = j["page_view_count"].get<int>();
    else
        logger::error("Invalid or missing 'page_view_count'");

    if (j.contains("page_step_size") && j["page_step_size"].is_number_integer()) {
        page_step_size_ = j["page_step_size"].get<int>();
        if (page_step_size_ < 1 || page_step_size_ > 2) {
            logger::error("Invalid value for 'page_step_size': {}", page_step_size_);
            page_view_count_ = 2;
        }
    } else
        logger::error("Invalid or missing 'page_step_size'");


    if (j.contains("open_tab") && j["open_tab"].is_number_integer())
        open_tab_ = j["open_tab"].get<int>();
    else
        logger::error("Invalid or missing 'open_tab'");

    if (j.contains("max_recent_documents") && j["max_recent_documents"].is_number_integer())
        max_recent_documents_ = j["max_recent_documents"].get<int>();
    else
        logger::error("Invalid or missing 'max_recent_documents'");


    if (j.contains("save_cadence_secs") && j["save_cadence_secs"].is_number_integer())
        save_cadence_secs_ = j["save_cadence_secs"].get<int>();
    else
        logger::error("Invalid or missing 'save_cadence_secs'");

    if (j.contains("dpi")) {
        if (j["dpi"].is_number_integer())
            dpi_ = j["dpi"].get<int>();
        else
            logger::error("Invalid value for 'dpi', setting to 96");
    } else
        logger::error("Missing 'dpi', setting to 96");

    if (j.contains("adaptive_dpi") && j["adaptive_dpi"].is_boolean())
        adaptive_dpi_ = j["adaptive_dpi"].get<bool>();

    if (j.contains("allow_oversize") && j["allow_oversize"].is_boolean())
        allow_oversize_ = j["allow_oversize"].get<bool>();
    else
        logger::error("Invalid or missing 'allow_oversize'");

    if (j.contains("theme") && j["theme"].is_string()) {
        std::string theme_str = j["theme"].get<std::string>();
        if (!string_to_theme(theme_str, theme_)) {
            logger::error("Invalid value for 'theme': " + theme_str);
        }
    } else
        logger::error("Invalid or missing 'theme'");


    fast_search_dialog_size_ = {100, 100, 480, 320};
    if (j.contains("fast_search_dialog_size") && j["fast_search_dialog_size"].is_array() &&
        j["fast_search_dialog_size"].size() == 4) {
        bool valid = true;
        std::array<int, 4> size = {};
        for (int i = 0; valid && i < 4; ++i) {
            auto x = j["fast_search_dialog_size"][i];
            if (x.is_number_integer())
                size[i] = x.get<int>();
            else
                valid = false;
        }
        if (valid)
            fast_search_dialog_size_ = size;
        else
            logger::error("Invalid entries in 'fast_search_dialog_size'");
    } else
        logger::info("Invalid or missing 'fast_search_dialog_size'");

    metronome_dialog_pos_ = {-1, -1, -1, -1};
    if (j.contains("metronome_dialog_pos") && j["metronome_dialog_pos"].is_array() &&
        j["metronome_dialog_pos"].size() == 4) {
        bool valid = true;
        std::array<int, 4> pos = {};
        for (int i = 0; valid && i < 4; ++i) {
            auto x = j["metronome_dialog_pos"][i];
            if (x.is_number_integer())
                pos[i] = x.get<int>();
            else
                valid = false;
        }
        if (valid)
            metronome_dialog_pos_ = pos;
        else
            logger::error("Invalid entries in 'metronome_dialog_pos'");
    }

    if (j.contains("border_margin") && j["border_margin"].is_number_integer())
        border_margin_ = j["border_margin"].get<int>();
    else
        logger::error("Invalid or missing 'border_margin'");


    if (j.contains("music_directory") && j["music_directory"].is_string())
        music_directory_ = canonical_path(path_from_utf8(j["music_directory"].get<std::string>()));
    else
        logger::error("Invalid or missing 'music_directory'");

    if (j.contains("log_level") && j["log_level"].is_string()) {
        std::string log_level_str = j["log_level"].get<std::string>();
        if (!string_to_log_level(log_level_str, log_level_))
            logger::error("Invalid value for 'log_level': " + log_level_str);
        else
            logger::error("Invalid or missing 'log_level'");
    }

    // Annotation font
    if (j.contains("annotation_font") && j["annotation_font"].is_object()) {
        auto& font_json = j["annotation_font"];
        if (font_json.contains("family") && font_json["family"].is_string())
            annotation_font_.family = font_json["family"].get<std::string>();
        if (font_json.contains("size") && font_json["size"].is_number())
            annotation_font_.size = font_json["size"].get<float>();
        if (font_json.contains("color") && font_json["color"].is_array() && font_json["color"].size() == 3) {
            annotation_font_.color = {font_json["color"][0].get<int>(), font_json["color"][1].get<int>(),
                                      font_json["color"][2].get<int>()};
        }
    }

    // sanity check
    if (open_tab_ < 0 || open_tab_ >= static_cast<int>(open_documents_.size()))
        open_tab_ = 0;

    // If all parsing succeeded
    valid_file = true;

CLEANUP:
    if (!valid_file && reset_on_error) {
        set_defaults();
        save();
    }
}


json ConfigFile::to_json() const
{
    json j;
    j["file_version"] = file_version_;
    j["restore_window_position"] = restore_window_position_;
    j["restore_documents"] = restore_documents_;
    j["zoom_to_content"] = zoom_to_content_;
    j["show_status_bar"] = show_status_bar_;
    j["dev_mode"] = dev_mode_;
    j["show_toolbar"] = show_toolbar_;
    j["show_menu"] = show_menu_;
    j["horiz_tabs"] = horiz_tabs_;
    j["allow_file_delete"] = allow_file_delete_;

    j["open_documents"] = json::array();
    for (const auto& doc : open_documents_) {
        json doc_json;
        doc_json["filename"] = path_to_utf8(doc.filename);
        doc_json["page"] = doc.page;
        doc_json["page_count"] = doc.page_count;
        doc_json["access_order"] = doc.access_order;
        doc_json["tab_order"] = doc.tab_order;
        j["open_documents"].push_back(doc_json);
    }

    j["recent_documents"] = json::array();
    for (const auto& path : recent_documents_)
        j["recent_documents"].push_back(path_to_utf8(path));

    j["app_size"] = app_size_;
    j["dev_dialog_size"] = dev_dialog_size_;
    j["toolbar_location"] = static_cast<int>(toolbar_location_);
    j["page_location"] = static_cast<int>(page_location_);
    j["page_vertical_location"] = static_cast<int>(page_vertical_location_);
    j["page_view_count"] = page_view_count_;
    j["page_step_size"] = page_step_size_;
    j["open_tab"] = open_tab_;
    j["max_recent_documents"] = max_recent_documents_;
    j["save_cadence_secs"] = save_cadence_secs_;
    j["dpi"] = dpi_;
    j["adaptive_dpi"] = adaptive_dpi_;
    j["allow_oversize"] = allow_oversize_;
    j["theme"] = theme_to_string(theme_);
    j["fast_search_dialog_size"] = fast_search_dialog_size_;
    j["metronome_dialog_pos"] = metronome_dialog_pos_;
    j["border_margin"] = border_margin_;
    j["music_directory"] = path_to_utf8(music_directory_);
    j["log_level"] = log_level_to_string(log_level_);
    j["tour_has_run"] = tour_has_run_;
    j["append_to_log"] = append_to_log_;
    j["musescore_export_overwrite"] = musescore_export_overwrite_;
    j["musescore_export_open_after"] = musescore_export_open_after_;
    j["musescore_path"] = path_to_utf8(musescore_path_);
    j["book_save_exports"] = book_save_exports_;
    j["dev_trace_while_debug_logging"] = trace_while_debug_logging_;
    j["dev_debug_annotations"] = debug_annotations_;

    // Annotation font
    json font_json;
    font_json["family"] = annotation_font_.family;
    font_json["size"] = annotation_font_.size;
    auto [r, g, b] = annotation_font_.color;
    font_json["color"] = {r, g, b};
    j["annotation_font"] = font_json;

    return j;
}

// Method to save configuration to file
void ConfigFile::save() const
{
    SAFE_METHOD;

    if (!save_operation_enabled_) {
        return;
    }

    json j = to_json();

    std::ofstream outfile(filename_, std::ios::out | std::ios::binary);
    if (!outfile.is_open()) {
        logger::error("Failed to open config file for writing: " + path_to_utf8(filename_));
        return;
    }

    // Write UTF-8 BOM (optional but helps some parsers)
    outfile << "\xEF\xBB\xBF";
    outfile << j.dump(4); // Pretty print with 4 spaces indentation
    outfile.close();
}


// Document management methods
void ConfigFile::add_recent_document(const fs::path& path)
{
    auto filename = canonical_path(path);

    // Remove path if already listed, and any entry whose file was deleted since
    // the config was read.
    recent_documents_.erase(std::remove_if(recent_documents_.begin(), recent_documents_.end(),
                                           [&filename](const fs::path& recent) {
                                               return !file_exists(recent) || recent == filename;
                                           }),
                            recent_documents_.end());
    // Add to the end
    recent_documents_.push_back(filename);
    // Trim to max_recent_documents
    if (recent_documents_.size() > static_cast<size_t>(max_recent_documents_)) {
        recent_documents_.erase(recent_documents_.begin(),
                                recent_documents_.begin() + (recent_documents_.size() - max_recent_documents_));
    }
    save();
}

void ConfigFile::update_document_access(const fs::path& filepath)
{
    auto filename = canonical_path(filepath);
    auto it = std::find_if(open_documents_.begin(), open_documents_.end(), [&filename](const OpenDocument& doc) {
        return doc.filename == filename;
    });

    if (it != open_documents_.end()) {
        // Remove the accessed document temporarily
        OpenDocument accessed_doc = *it;
        open_documents_.erase(it);

        // Renumber remaining documents
        std::sort(open_documents_.begin(), open_documents_.end(), [](const OpenDocument& a, const OpenDocument& b) {
            return a.access_order < b.access_order;
        });

        for (size_t i = 0; i < open_documents_.size(); ++i) {
            open_documents_[i].access_order = static_cast<int>(i + 2);
        }

        // Add accessed document back as most recent (1)
        accessed_doc.access_order = 1;
        open_documents_.insert(open_documents_.begin(), accessed_doc);

        save();
    }
}


void ConfigFile::set_open_documents(const std::vector<OpenDocument>& value)
{
    open_documents_ = value;
    for (OpenDocument& doc : open_documents_)
        doc.filename = canonical_path(doc.filename);

    // Sort by access_order and renumber to be consecutive
    std::sort(open_documents_.begin(), open_documents_.end(), [](const OpenDocument& a, const OpenDocument& b) {
        return a.access_order < b.access_order;
    });

    for (size_t i = 0; i < open_documents_.size(); ++i) {
        open_documents_[i].access_order = static_cast<int>(i + 1);
    }

    // Ensure tab_order values are valid and consecutive
    std::sort(open_documents_.begin(), open_documents_.end(), [](const OpenDocument& a, const OpenDocument& b) {
        return a.tab_order < b.tab_order;
    });

    for (size_t i = 0; i < open_documents_.size(); ++i) {
        open_documents_[i].tab_order = static_cast<int>(i);
    }

    save();
}


void ConfigFile::add_new_document(const fs::path& filepath, int page, int page_count)
{
    // Increment all existing documents' access_order
    for (auto& doc : open_documents_)
        ++doc.access_order;

    // Find the highest tab_order
    int max_tab_order = -1;
    for (const auto& doc : open_documents_) {
        max_tab_order = std::max(max_tab_order, doc.tab_order);
    }

    // Add new document with access_order = 1 and tab_order at the end
    open_documents_.push_back({canonical_path(filepath), page, page_count, 1, max_tab_order + 1});

    save();
}


// Utility methods
void ConfigFile::set_defaults()
{
    file_version_ = 1;
    restore_window_position_ = true;
    restore_documents_ = true;
    zoom_to_content_ = true;
    show_status_bar_ = false;
    show_toolbar_ = true;
    show_menu_ = true;
    horiz_tabs_ = true;
    allow_file_delete_ = false;
    open_documents_.clear();
    recent_documents_.clear();
    app_size_ = {10, 10, 1280, 1024};
    dev_dialog_size_ = {0, 0, 0, 0};

    toolbar_location_ = ToolbarLocation::Left;
    page_location_ = PageLocation::Center;
    page_vertical_location_ = PageVerticalLocation::Top;
    page_view_count_ = 2;
    page_step_size_ = 2;
    open_tab_ = -1;
    max_recent_documents_ = 50;
    save_cadence_secs_ = 15;
    dpi_ = 360;
    adaptive_dpi_ = true;
    allow_oversize_ = false;
    theme_ = Theme::Dark;
    fast_search_dialog_size_ = {-1, -1, 640, 800};
    metronome_dialog_pos_ = {-1, -1, -1, -1};
    border_margin_ = 10;
    music_directory_ = "";
    log_level_ = LogLevel::Normal;
    trace_while_debug_logging_ = true;
    debug_annotations_ = false;
    dev_mode_ = false;
    tour_has_run_ = false;
    append_to_log_ = false;
    musescore_path_ = "C:\\Program Files\\MuseScore 4\\bin\\MuseScore4.exe";
    musescore_export_overwrite_ = true;
    musescore_export_open_after_ = true;
    book_save_exports_ = false;
    annotation_font_ = FontInfo {}; // Use FontInfo defaults
}
