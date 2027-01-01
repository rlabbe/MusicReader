#pragma once

#include <atomic>

// Identifies one bookmark or one annotation of a document. The value comes from a counter, so it stays the same when
// the item moves in its vector or tree. A default constructed handle identifies nothing.
class Handle {
public:
    static constexpr inline int no_handle = -1;

private:
    int handle_ = no_handle;

public:
    Handle() = default;
    explicit Handle(int h)
        : handle_(h)
    {
    }

    // A handle that no other bookmark or annotation of this run has. Safe to call from any thread.
    static Handle next()
    {
        static std::atomic<int> counter = 0;
        return Handle(++counter);
    }

    Handle& operator=(int h)
    {
        handle_ = h;
        return *this;
    }

    operator int() const { return handle_; }
    operator bool() const { return handle_ != no_handle; }
    void clear() { handle_ = no_handle; }
};

inline bool operator==(const Handle& lhs, const Handle& rhs)
{
    return static_cast<int>(lhs) == static_cast<int>(rhs);
}
