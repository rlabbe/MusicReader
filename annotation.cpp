#include "annotation.h"
#include <atomic>
#include <QFontMetrics>
#include <QFont>
#pragma warning(push, 0)
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#pragma warning(pop)
#include "logger.h"

using namespace std;

Annotation::Annotation(const string& text,
                       int page_num,
                       float x,
                       float y,
                       float width,
                       float height,
                       const FontInfo& font_info)
    : handle_(generate_uuid())
    , page_num_(page_num)
    , x_(x)
    , y_(y)
    , width_(width)
    , height_(height)
    , text_(text)
    , font_info_(font_info)
{
}


int Annotation::generate_uuid()
{
    static atomic<int> id = 0;
    return ++id;
}
