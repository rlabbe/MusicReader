#include "bookmark.h"
#include <atomic>
#pragma warning(push, 0)
#include <mupdf/fitz.h>
#pragma warning(pop)
#include "logger.h"
#include "json.hpp"

using namespace std;

Bookmark::Bookmark(string title)
    : title_(move(title))
    , handle_(generate_uuid())
{
}


Bookmark::Bookmark(string title, int page_num)
    : title_(move(title))
    , handle_(generate_uuid())
{
    if (page_num > 0)
        page_num_ = page_num;
}


void Bookmark::add_child(const Bookmark& bookmark)
{
    Bookmark child = bookmark;
    child.parent_handle_ = handle_; // Ensure child correctly tracks parent
    children_.push_back(move(child));
}


bool Bookmark::remove_child(const BookmarkHandle& handle)
{
    for (auto it = children_.begin(); it != children_.end(); ++it) {
        if (it->handle_ == handle) {
            children_.erase(it);
            return true;
        }
        if (auto removed = it->remove_child(handle))
            return true;
    }
    return false;
}


Bookmark* Bookmark::find(const BookmarkHandle& handle)
{
    if (this->handle_ == handle)
        return this;

    for (auto& child : children_) {
        if (auto result = child.find(handle))
            return result;
    }
    return nullptr;
}


int Bookmark::generate_uuid()
{
    static atomic<int> id = 0;
    return ++id;
}


vector<Bookmark> convert_outline_to_bookmarks(fz_outline* outline)
{
    vector<Bookmark> bookmarks;

    while (outline) {
        string title = outline->title ? outline->title : ""; // Ensure valid UTF-8 title

        if (outline->page.chapter != 0)
            logger::error("Unexpected non-zero chapter in fz_outline: " + to_string(outline->page.chapter));

        Bookmark bookmark(title, outline->page.page + 1); // page numbers are 0-based

        if (outline->down) {
            auto children = convert_outline_to_bookmarks(outline->down);
            for (auto& child : children)
                bookmark.add_child(child);
        }

        bookmarks.push_back(move(bookmark));
        outline = outline->next; // Move to the next sibling
    }
    return bookmarks;
}


nlohmann::json to_json(const vector<Bookmark>& bookmarks)
{
    function<nlohmann::json(const vector<Bookmark>&)> convert = [&](const vector<Bookmark>& bmarks) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& b : bmarks) {
            nlohmann::json obj;
            obj["title"] = b.title_;
            if (b.page_num_.has_value())
                obj["page_num"] = b.page_num_.value();
            obj["children"] = convert(b.children_);
            arr.push_back(obj);
        }
        return arr;
    };

    return convert(bookmarks);
}


vector<Bookmark> json_to_bookmark(const nlohmann::json& bookmarks)
{
    function<vector<Bookmark>(const nlohmann::json&)> convert = [&](const nlohmann::json& arr) {
        vector<Bookmark> bmarks;
        for (const auto& item : arr) {
            string title = item.at("title").get<string>();
            optional<int> page_num;
            if (item.contains("page_num"))
                page_num = item.at("page_num").get<int>();

            Bookmark b = page_num.has_value() ? Bookmark(title, page_num.value()) : Bookmark(title);
            if (item.contains("children")) {
                const auto children = convert(item.at("children"));
                for (const auto& child : children)
                    b.add_child(child);
            }
            bmarks.push_back(b);
        }
        return bmarks;
    };

    return convert(bookmarks);
}
