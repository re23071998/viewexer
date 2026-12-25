#pragma once

#include <filesystem>
#include <vector>

namespace viewexer {

class FolderNavigator {
public:
    void open_file(const std::filesystem::path& target_file);

    bool empty() const { return files_.empty(); }
    size_t count() const { return files_.size(); }
    size_t current_index() const { return index_; }
    const std::filesystem::path& current_path() const;

    std::filesystem::path peek_next() const;
    std::filesystem::path peek_prev() const;

    bool step_next();
    bool step_prev();

private:
    std::vector<std::filesystem::path> files_;
    size_t index_ = 0;
};

} // namespace viewexer
