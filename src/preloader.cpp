#include "preloader.h"

#include <algorithm>
#include <cwctype>

namespace viewexer {

ImagePreloader::ImagePreloader(size_t max_cache_bytes)
    : max_bytes_(max_cache_bytes),
      worker_(&ImagePreloader::worker_loop, this) {}

ImagePreloader::~ImagePreloader() {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

std::wstring ImagePreloader::normalize_key(const std::filesystem::path& p) {
    std::wstring s = p.wstring();
    for (wchar_t& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

CachedImage ImagePreloader::get_or_load(const std::filesystem::path& path) {
    const std::wstring key = normalize_key(path);
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = cache_.find(key);
        if (it != cache_.end()) {
            it->second.last_used = ++clock_;
            return {it->second.image, {}};
        }
    }

    LoadResult res = load_image_file(path);
    if (!res.image) {
        return {nullptr, std::move(res.error)};
    }

    auto sp = std::make_shared<ImageData>(std::move(*res.image));
    const size_t bytes = sp->memory_bytes();

    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (bytes <= max_bytes_) {
            auto& entry = cache_[key];
            current_bytes_ -= entry.bytes;
            entry.image = sp;
            entry.bytes = bytes;
            entry.last_used = ++clock_;
            current_bytes_ += bytes;
            evict_if_needed_locked(keep_keys_);
        }
    }
    return {sp, {}};
}

void ImagePreloader::prefetch(const std::vector<std::filesystem::path>& targets,
                              const std::vector<std::filesystem::path>& keep_paths) {
    std::lock_guard<std::mutex> lock(mtx_);
    keep_keys_.clear();
    keep_keys_.reserve(keep_paths.size());
    for (const auto& kp : keep_paths) {
        keep_keys_.push_back(normalize_key(kp));
    }

    queue_.clear();
    for (const auto& t : targets) {
        const std::wstring k = normalize_key(t);
        if (cache_.find(k) == cache_.end()) {
            queue_.push_back(t);
        }
    }
    evict_if_needed_locked(keep_keys_);
    if (!queue_.empty()) {
        cv_.notify_one();
    }
}

void ImagePreloader::clear() {
    std::lock_guard<std::mutex> lock(mtx_);
    queue_.clear();
    cache_.clear();
    keep_keys_.clear();
    current_bytes_ = 0;
}

size_t ImagePreloader::cached_bytes() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return current_bytes_;
}

void ImagePreloader::evict_if_needed_locked(const std::vector<std::wstring>& keep_keys) {
    // First, drop anything outside the active [prev, current, next] window so RAM
    // doesn't accumulate while browsing a folder of high-res images.
    if (!keep_keys.empty()) {
        for (auto it = cache_.begin(); it != cache_.end(); ) {
            const bool kept = std::find(keep_keys.begin(), keep_keys.end(), it->first) != keep_keys.end();
            if (!kept) {
                current_bytes_ -= it->second.bytes;
                it = cache_.erase(it);
            } else {
                ++it;
            }
        }
    }

    while (current_bytes_ > max_bytes_ && cache_.size() > 1) {
        auto victim = cache_.end();
        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (victim == cache_.end() || it->second.last_used < victim->second.last_used) {
                victim = it;
            }
        }
        if (victim == cache_.end()) break;
        current_bytes_ -= victim->second.bytes;
        cache_.erase(victim);
    }
}

void ImagePreloader::worker_loop() {
    while (true) {
        std::filesystem::path next_path;
        {
            std::unique_lock<std::mutex> lock(mtx_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            next_path = std::move(queue_.front());
            queue_.pop_front();

            const std::wstring key = normalize_key(next_path);
            if (cache_.find(key) != cache_.end()) {
                continue;
            }
        }

        LoadResult res = load_image_file(next_path);
        if (!res.image) continue;

        auto sp = std::make_shared<ImageData>(std::move(*res.image));
        const size_t bytes = sp->memory_bytes();
        const std::wstring key = normalize_key(next_path);

        std::lock_guard<std::mutex> lock(mtx_);
        if (bytes > max_bytes_) continue; // Too huge to prefetch (e.g. >512 MiB EXR).
        if (cache_.find(key) != cache_.end()) continue;

        cache_[key] = CacheEntry{std::move(sp), bytes, ++clock_};
        current_bytes_ += bytes;
        evict_if_needed_locked(keep_keys_);
    }
}

} // namespace viewexer
