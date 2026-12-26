#pragma once

#include <filesystem>
#include <vector>

namespace viewexer {

class FolderNavigator {
public:
    void open_file(const std::filesystem::path& target_file, bool prefer_fileshelf = false);

    bool empty() const { return files_.empty(); }
    size_t count() const { return files_.size(); }
    size_t current_index() const { return index_; }
    const std::filesystem::path& current_path() const;

    bool has_next() const { return !files_.empty() && index_ + 1 < files_.size(); }
    bool has_prev() const { return !files_.empty() && index_ > 0; }
    bool has_ocio_files() const { return has_ocio_files_; }

    std::filesystem::path peek_next() const;
    std::filesystem::path peek_prev() const;
    std::filesystem::path peek_offset(int delta) const;

    bool step_next();
    bool step_prev();

private:
    std::vector<std::filesystem::path> files_;
    size_t index_ = 0;
    bool has_ocio_files_ = false;
};

} // namespace viewexer
