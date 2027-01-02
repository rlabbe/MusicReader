#pragma once

#include <memory>
#include <string>
#include <vector>
#include "page.h"

class Document;

class PageRenderer {
public:
    PageRenderer(Document* document);

    void replace_document(Document* document) { document_ = document; }

    // ==================== QUERY CURRENT STATE ====================

    // Get the total number of pages (virtual count in performance mode)
    // This is what controls should use for their maximum value
    int page_count() const;

    // Get current 1-based index into the page sequence
    // This is what controls should use for their current value
    int current_index() const;

    // Get display string for current position (e.g., "1", "1a", "2")
    // This is what should be shown in status bars or labels
    std::string current_page_display() const;

    // Get list of ALL page display strings for populating dropdowns
    // In normal mode: ["1", "2", "3", "4"]
    // In performance mode with break on page 1: ["1a", "1b", "2", "3", "4"]
    std::vector<std::string> get_all_page_displays() const;

    // ==================== NAVIGATION ====================

    // Move forward/backward in the sequence
    // Automatically handles segment boundaries in performance mode
    void next();
    void prev();
    bool can_go_next() const;
    bool can_go_prev() const;

    // Go to a specific index in the sequence (1-based)
    // This is what controls call: scrollbar, combobox, etc.
    // Index must be in range [1, page_count()]
    void goto_index(int index);

    // Go to a specific physical page number (1-based, from bookmarks/goto dialog)
    // This maps the physical page to the appropriate index internally
    // If in performance mode and the page has segments, goes to first segment
    void goto_physical_page(int physical_page);

    // ==================== PAGE RENDERING ====================

    // Get the page at a specific index without changing current position
    // In normal mode: returns the full page
    // In performance mode: returns the cropped page for that segment
    Page get_page_at_index(int index, int width_px) const;

    // Map an index to physical page and segment (for UI callbacks)
    struct Position {
        int physical_page; // 1-based physical page number
        int segment_index; // 0-based segment within the page
    };
    Position index_to_position(int index) const;

    // Full page normalized (0.0-1.0) vertical range that this index's segment
    // covers. In normal mode or for pages without breaks, returns [0.0, 1.0].
    // Used to translate per-page normalized data (e.g. paper crops) from
    // full page coordinates into the coordinate space of an already sliced
    // segment image.
    struct SegmentRange {
        double top = 0.0;
        double bottom = 1.0;

        // The rows of an image of the whole page, full_page pixels in size,
        // that this range covers, as a rectangle in that image. The whole
        // image when the range is the whole page or covers no rows.
        QRect rows(QSize full_page) const
        {
            int first = static_cast<int>(top * full_page.height());
            int last = static_cast<int>(bottom * full_page.height());
            if (last <= first)
                return QRect(QPoint(0, 0), full_page);
            return QRect(0, first, full_page.width(), last - first);
        }
    };
    SegmentRange get_segment_range(int index) const;

private:
    Document* document_;

    // The single source of truth: current position in the virtual page sequence
    int current_index_;

    // Map a physical page (and optionally segment) to an index
    int position_to_index(int physical_page, int segment_index = 0) const;

    // Get number of segments for a physical page
    // Returns 1 in normal mode, 1+ in performance mode depending on breaks
    int segment_count(int physical_page) const;

    // Get total physical page count
    int physical_page_count() const;

    // Format display string for a position
    std::string format_display(int physical_page, int segment_index) const;
};
