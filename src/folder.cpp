#include "folder.h"
#include "loader.h"

#include <windows.h>
#include <shlwapi.h>

#include <algorithm>

namespace viewexer {

void FolderNavigator::open_file(const std::filesystem::path& target_file) {
    files_.clear();
    index_ = 0;

    std::error_code ec;
    const auto canonical_target = std::filesystem::weakly_canonical(target_file, ec);
    const auto dir = canonical_target.parent_path();
    if (dir.empty() || !std::filesystem::exists(dir, ec)) {
        if (std::filesystem::exists(target_file, ec)) {
            files_.push_back(target_file);
        }
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const auto& p = entry.path();
        if (is_supported_image_extension(p.extension().wstring())) {
            files_.push_back(p);
        }
    }

    std::sort(files_.begin(), files_.end(), [](const auto& a, const auto& b) {
        return StrCmpLogicalW(a.filename().c_str(), b.filename().c_str()) < 0;
    });

    const auto target_name = canonical_target.filename().wstring();
    for (size_t i = 0; i < files_.size(); ++i) {
        if (_wcsicmp(files_[i].filename().c_str(), target_name.c_str()) == 0) {
            index_ = i;
            return;
        }
    }

    if (files_.empty() && std::filesystem::exists(target_file, ec)) {
        files_.push_back(target_file);
        index_ = 0;
    }
}

const std::filesystem::path& FolderNavigator::current_path() const {
    static const std::filesystem::path kEmpty;
    return files_.empty() ? kEmpty : files_[index_];
}

std::filesystem::path FolderNavigator::peek_next() const {
    if (!has_next()) return {};
    return files_[index_ + 1];
}

std::filesystem::path FolderNavigator::peek_prev() const {
    if (!has_prev()) return {};
    return files_[index_ - 1];
}

bool FolderNavigator::step_next() {
    if (!has_next()) return false;
    ++index_;
    return true;
}

bool FolderNavigator::step_prev() {
    if (!has_prev()) return false;
    --index_;
    return true;
}

} // namespace viewexer
