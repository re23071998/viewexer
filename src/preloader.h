#pragma once

#include "image.h"
#include "loader.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace viewexer {

struct CachedImage {
    std::shared_ptr<const ImageData> image;
    std::string error;
};

// Background image preloader with strict RAM budget (evicts furthest entries first).
class ImagePreloader {
public:
    explicit ImagePreloader(size_t max_cache_bytes = 512ULL * 1024ULL * 1024ULL);
    ~ImagePreloader();

    // Returns immediately from cache if ready, else loads synchronously and caches.
    CachedImage get_or_load(const std::filesystem::path& path);

    // Schedules background decoding for adjacent paths (e.g. idx+1, idx-1).
    // Paths in `keep_paths` are protected from eviction when within budget.
    void prefetch(const std::vector<std::filesystem::path>& targets,
                  const std::vector<std::filesystem::path>& keep_paths);

    void clear();
    size_t cached_bytes() const;

private:
    struct CacheEntry {
        std::shared_ptr<const ImageData> image;
        size_t bytes = 0;
        uint64_t last_used = 0;
    };

    static std::wstring normalize_key(const std::filesystem::path& p);
    void worker_loop();
    void evict_if_needed_locked(const std::vector<std::wstring>& keep_keys);

    size_t max_bytes_;
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    std::unordered_map<std::wstring, CacheEntry> cache_;
    std::deque<std::filesystem::path> queue_;
    std::vector<std::wstring> keep_keys_;
    size_t current_bytes_ = 0;
    uint64_t clock_ = 0;
    bool stop_ = false;
    std::thread worker_;
};

} // namespace viewexer
