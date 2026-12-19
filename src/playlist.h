#pragma once

#include <string>
#include <vector>

namespace cordsfm {

class Playlist {
public:
    void ScanDirectory(const std::wstring& dir, bool shuffle);
    bool Empty() const { return tracks_.empty(); }
    size_t Size() const { return tracks_.size(); }
    size_t CurrentIndex() const { return index_; }

    std::wstring Current() const;
    std::wstring Next();
    std::wstring Prev();

private:
    std::vector<std::wstring> tracks_;
    size_t index_ = 0;
};

} // namespace cordsfm
