#pragma once

// A page is one rendered page of the PDF: the image, its page number and the
// border of its content. The document keeps pages as Page, which holds the
// image as a QImage in the smaller grayscale or mono format. The UI displays
// pages as PixmapPage, which holds a QPixmap. Both are PageT<Image>; the
// shared fields and operations are written once in the template below.
//
// The other functions in this file crop pages to their border, apply paper
// crops to the border and make blank pages for the 2 page mode.

#include <QPixmap>
#include <QImage>
#include <QSize>
#include <algorithm>
#include "border.h"
#include "logger.h"
#include "performance_data.h"


// Converts between the two image types a page can store.
template<typename Image> struct PageImage;

template<> struct PageImage<QImage> {
    static QImage from(const QImage& image) { return image; }
    static QImage from(const QPixmap& pixmap) { return pixmap.toImage(); }
};

template<> struct PageImage<QPixmap> {
    static QPixmap from(const QImage& image)
    {
        TRACE_CALL;
        if (image.isNull())
            return QPixmap();
        QPixmap pixmap = QPixmap::fromImage(image);
        pixmap.setDevicePixelRatio(image.devicePixelRatio());
        return pixmap;
    }

    static QPixmap from(const QPixmap& pixmap) { return pixmap; }
};


template<typename Image> inline Image resize_by_border(const Image& img, const Border& border, int relief = 0)
{
    if (img.isNull())
        return img;

    int left = std::max(0, border.left - relief);
    int top = std::max(0, border.top - relief);
    int width = border.right - border.left + (2 * relief);
    int height = border.bottom - border.top + (2 * relief);

    return img.copy(left, top, width, height);
}


// A page is an image plus its page number and border.
template<typename Image> struct PageT {
    Image img;
    int page_num {1};
    Border border;
    bool double_page {false}; // use if constructed from 2 pages for viewing

    // The row of the whole page image at which img begins. 0 for a whole
    // page; the first row of the segment for a performance mode segment.
    int top_row {0};

    PageT() {}
    explicit PageT(int num)
        : page_num(num)
    {
    }

    template<typename Other>
    PageT(const Other& image, int page_number, bool doubled)
        : img(PageImage<Image>::from(image))
        , page_num(page_number)
        , double_page(doubled)
    {
        border = find_content_edges(image);
    }

    PageT(const Image& image, const Border& precomputed_border, int page_number, bool doubled)
        : img(image)
        , page_num(page_number)
        , border(precomputed_border)
        , double_page(doubled)
    {
    }

    // Convert from a page that stores the other image type, keeping the border,
    // page number and top row.
    template<typename Other>
    PageT(const PageT<Other>& other)
        : img(PageImage<Image>::from(other.img))
        , page_num(other.page_num)
        , border(other.border)
        , double_page(other.double_page)
        , top_row(other.top_row)
    {
    }

    bool is_empty() const { return img.isNull(); }
    QSize shape() const { return img.isNull() ? QSize() : img.size(); }
    QSize size() const { return shape(); }
    int width() const { return shape().width(); }
    int height() const { return shape().height(); }

    QPixmap as_pixmap() const { return PageImage<QPixmap>::from(img); }

    Image resize_by_border(int relief = 0) const
    {
        TRACE_CALL;
        return ::resize_by_border(img, border, relief);
    }
};

// Page keeps a QImage so the document can use the smallest image format.
// PixmapPage keeps a QPixmap for the UI. Both are the same template.
using Page = PageT<QImage>;
using PixmapPage = PageT<QPixmap>;


inline QRect border_to_qrect(const Border& border, int relief)
{
    return QRect(border.left - relief, border.top - relief, border.right - border.left + (2 * relief),
                 border.bottom - border.top + (2 * relief));
}


// Override the top and/or bottom of an auto detected border with a user defined
// paper crop. page_img_height_pixels MUST be the height in pixels of the
// rendered QImage the border was computed from (same pixel space). Left/right
// come through unchanged. If the crop sets only one side, the other side
// retains its auto detected value.
inline Border apply_paper_crop(const Border& b, const PaperCrop& crop, int page_img_height_pixels)
{
    Border result = b;
    if (crop.top) {
        int y = static_cast<int>(*crop.top * page_img_height_pixels);
        result.top = std::clamp(y, 0, page_img_height_pixels);
    }
    if (crop.bottom) {
        int y = static_cast<int>(*crop.bottom * page_img_height_pixels);
        result.bottom = std::clamp(y, 0, page_img_height_pixels);
    }
    return result;
}


inline QImage make_blank_image(const QImage& source)
{
    QImage blank(source.size(), source.format());
    blank.setDevicePixelRatio(source.devicePixelRatio());
    blank.fill(Qt::white);
    return blank;
}


inline QPixmap make_blank_image(const QPixmap& source)
{
    QPixmap blank(source.size());
    blank.setDevicePixelRatio(source.devicePixelRatio());
    blank.fill(Qt::white);
    return blank;
}


// Create a blank image in the target page that is of the same
// size and format as in the source.
//
// This is to make it easy to have a blank page at the
// end of a document for viewing in 2 page mode with
// odd # of pages.
//
// returns true if the source image is not null, false otherwise,
// but stil works if source is null, it then just ensures the target
// is also null.
template<typename Image> inline bool copy_blank_image(const PageT<Image>& source, PageT<Image>& target)
{
    if (source.img.isNull()) {
        if (!target.img.isNull())
            target.img = Image();
        return false;
    }

    target.img = make_blank_image(source.img);
    target.border = source.border;
    target.page_num = source.page_num;
    target.double_page = source.double_page;
    target.top_row = source.top_row;
    return true;
}
