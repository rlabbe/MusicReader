#include "annotation.h"
#include "logger.h"

using namespace std;

Annotation::Annotation(const string& text,
                       int page_num,
                       float x,
                       float y,
                       float width,
                       float height,
                       const FontInfo& font_info)
    : handle_(Handle::next())
    , page_num_(page_num)
    , x_(x)
    , y_(y)
    , width_(width)
    , height_(height)
    , text_(text)
    , font_info_(font_info)
{
}
