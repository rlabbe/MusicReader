#pragma once

#include <filesystem>
#include <vector>
#include <map>
#include <optional>

// Per page paper boundary crop. top/bottom are normalized positions
// (0.0-1.0 of full page height); left/right are normalized positions
// (0.0-1.0 of full page width). When set, they override the auto detected
// border in zoom to content rendering. Each field is independent and may
// be unset.
struct PaperCrop {
    std::optional<double> top;
    std::optional<double> bottom;
    std::optional<double> left;
    std::optional<double> right;

    bool empty() const { return !top && !bottom && !left && !right; }
};

// One side of a PaperCrop: &PaperCrop::top, &PaperCrop::bottom, &PaperCrop::left or &PaperCrop::right.
using PaperCropSide = std::optional<double> PaperCrop::*;

// Manages data related to performance mode for sheet music performance mode.
//
// Stores page breaks that split physical PDF pages into multiple virtual pages
// for performance use. Break positions are stored as normalized coordinates (0.0-1.0)
// relative to page height, making them independent of DPI.
//
// Also stores optional per-page paper crops (top/bottom cutoff lines) used
// to exclude titles and footers when zoom to content is on.
//
// This is the in memory model only. Persistence is handled by the
// document_info module, which stores this data as one section of the
// document's .mrd file.
class PerformanceData {
public:
    PerformanceData() = default;

    // Add a page break at the specified normalized position (0.0-1.0) on the page.
    // Breaks are automatically kept sorted. Duplicate positions are ignored.
    void add_page_break(int page_num, double normalized_position);

    // Remove a specific page break at the given position (uses epsilon comparison).
    void remove_page_break(int page_num, double normalized_position);

    // Remove all page breaks for the specified page.
    void remove_page_breaks(int page_num);

    // Get all page breaks for a specific page, sorted in ascending order.
    // Returns empty vector if no breaks exist for this page.
    const std::vector<double>& get_page_breaks(int page_num) const;

    // Check if a specific page has any breaks.
    bool has_breaks(int page_num) const;

    // Set one side's paper crop line for a page, replacing any existing line on that side. Normalized 0.0-1.0 of
    // the full page height for top and bottom, of the full page width for left and right.
    void set_paper_crop(int page_num, PaperCropSide side, double normalized_position);

    // Clear one side's paper crop for a page (if any). If no crop remains on the page, the page entry is erased
    // entirely.
    void clear_paper_crop(int page_num, PaperCropSide side);

    // Get the paper crop for a page, or nullptr if none exists.
    const PaperCrop* get_paper_crop(int page_num) const;

    // Full read access to the stored data, for serialization by document_info.
    const std::map<int, std::vector<double>>& all_page_breaks() const { return page_breaks_; }
    const std::map<int, PaperCrop>& all_paper_crops() const { return paper_crops_; }

    // Opaque metronome state JSON (compact single line). Empty string means
    // "use defaults". This class only stores the value. The metronome library
    // interprets it.
    const std::string& metronome_state() const { return metronome_state_; }
    void set_metronome_state(const std::string& json) { metronome_state_ = json; }

    // Check if there is any playback data at all.
    bool empty() const { return page_breaks_.empty() && paper_crops_.empty() && metronome_state_.empty(); }

private:
    // Map from page number to list of break positions (normalized 0.0-1.0).
    // Each vector is kept sorted.
    std::map<int, std::vector<double>> page_breaks_;

    // Map from page number to its paper crop. Absent pages have no crop.
    std::map<int, PaperCrop> paper_crops_;

    std::string metronome_state_;
};
