#include "border.h"

#include <algorithm>
#include <QImage>
#include <QPixmap>
#include <QRect>

using namespace std;

Border Border::adjust(const QPixmap& img, int top_margin, int side_margin) const
{
    if (top_margin == 0 && side_margin == 0)
        return *this;

    int width = img.width();
    int height = img.height();

    int new_top = max(0, top - top_margin);
    int new_bottom = min(height, bottom + top_margin);
    int new_left = max(0, left - side_margin);
    int new_right = min(width, right + side_margin);

    return Border {.top = new_top, .bottom = new_bottom, .left = new_left, .right = new_right};
}


Border Border::from_qrect(const QRect& qrect)
{
    return Border {.top = qrect.top(), .bottom = qrect.bottom(), .left = qrect.left(), .right = qrect.right()};
}


Border find_content_edges(const QImage& img, int black_pixel_threshold)
{
    if (img.isNull()) {
        return Border {0, 0, 0, 0}; // Handle empty images
    }

    // Convert to grayscale if needed
    QImage grayscale = img;
    if (img.format() != QImage::Format_Grayscale8)
        grayscale = img.convertToFormat(QImage::Format_Grayscale8);

    int width = grayscale.width();
    int height = grayscale.height();
    const uchar* data = grayscale.bits();
    int bytes_per_line = grayscale.bytesPerLine();

    // Apply binary thresholding: everything above MIN_WHITE becomes 255 (white), below becomes 0 (black)
    constexpr int MIN_WHITE = 172;
    QImage binary(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < height; ++y) {
        const uchar* src = data + y * bytes_per_line;
        uchar* dst = binary.scanLine(y);
        for (int x = 0; x < width; ++x)
            dst[x] = (src[x] > MIN_WHITE) ? 255 : 0;
    }

    const uchar* binary_data = binary.bits();
    int binary_stride = binary.bytesPerLine();

    auto count_black_pixels = [&](const uchar* line, int length) -> int {
        return count(line, line + length, 0);
    };

    int top = 0, bottom = height, left = 0, right = width;

    vector<int> counts;
    counts.reserve(max(width, height));

    // When a scan finds no ink, counts holds every line of the image and backing up would move the edge outside it.
    bool found = false;

    // maybe an odd algorithm, but, find first significant black grouping of pixels
    // on a scan line. Then, back up and if previous lines also had black, keep going
    // Needs to be replaced with connected components or something.

    // Find top edge
    for (int i = 0; i < height; ++i) {
        int count = count_black_pixels(binary_data + i * binary_stride, width);
        if (count > black_pixel_threshold) {
            top = i;
            found = true;
            break;
        }
        counts.push_back(count);
    }

    while (found && !counts.empty() && counts.back() > 1) {
        --top;
        counts.pop_back();
    }
    counts.clear();

    // Find bottom edge
    found = false;
    for (int i = height - 1; i >= 0; --i) {
        int count = count_black_pixels(binary_data + i * binary_stride, width);
        if (count > black_pixel_threshold) {
            bottom = i;
            found = true;
            break;
        }
        counts.push_back(count);
    }
    while (found && !counts.empty() && counts.back() > 1) {
        ++bottom;
        counts.pop_back();
    }
    counts.clear();

    // Find left edge
    found = false;
    for (int i = 0; i < width; ++i) {
        int count = 0;
        for (int j = 0; j < height; ++j) {
            if (binary_data[j * binary_stride + i] == 0)
                count++;
        }
        if (count > black_pixel_threshold) {
            left = i;
            found = true;
            break;
        }
        counts.push_back(count);
    }
    while (found && !counts.empty() && counts.back() > 1) {
        --left;
        counts.pop_back();
    }
    counts.clear();

    // Find right edge
    found = false;
    for (int i = width - 1; i >= 0; --i) {
        int count = 0;
        for (int j = 0; j < height; ++j) {
            if (binary_data[j * binary_stride + i] == 0)
                count++;
        }
        if (count > black_pixel_threshold) {
            right = i;
            found = true;
            break;
        }
        counts.push_back(count);
    }

    while (found && !counts.empty() && counts.back() > 1) {
        ++right;
        counts.pop_back();
    }

    return Border {.top = top, .bottom = bottom, .left = left, .right = right};
}


Border find_content_edges(const QPixmap& img, int black_pixel_threshold)
{
    return find_content_edges(img.toImage(), black_pixel_threshold);
}


Border zoom_border(const Border& ink, int width, int height)
{
    // Music systems span the page, so ink this wide is music and only the side margins are trimmed. Narrower ink,
    // such as a short last system, a title or a photo, keeps the whole width.
    constexpr double min_width_share = 0.75;

    // Cropping away more than half the height would enlarge a page that holds a system or two far past its neighbors.
    constexpr double min_height_share = 0.3;

    Border result = ink;
    if (ink.right - ink.left < min_width_share * width) {
        result.left = 0;
        result.right = width;
    }
    if (ink.bottom - ink.top < min_height_share * height) {
        result.top = 0;
        result.bottom = height;
    }
    return result;
}
