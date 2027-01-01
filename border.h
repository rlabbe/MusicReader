#pragma once

class QImage;
class QPixmap;
class QRect;

struct Border {
    int top {0};
    int bottom {0};
    int left {0};
    int right {0};

    Border adjust(const QPixmap& img, int top_margin, int side_margin) const;

    static Border from_qrect(const QRect& qrect);
};

Border find_content_edges(const QImage& img, int black_pixel_threshold = 5);

// Returns the border that zoom to content crops a whole page of width x height pixels to, given the ink border from
// find_content_edges. Each direction is cropped only when the ink fills enough of it; otherwise that direction shows
// the whole page. Performance mode sections are cropped to their ink and do not use this.
Border zoom_border(const Border& ink, int width, int height);

Border find_content_edges(const QPixmap& img, int black_pixel_threshold = 5);
