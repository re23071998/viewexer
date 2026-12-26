#pragma once

#include "image.h"
#include "loader.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace viewexer {

struct CachedImage {
    std::shared_ptr<const ImageData> image;
    std::string error;
};

// Multi-threaded async image preloader with in-flight deduplication and strict RAM budget.
class ImagePreloader {
public:
    using LoadCallback = std::function<void(uint64_t generation, CachedImage result)>;

    explicit ImagePreloader(size_t max_cache_bytes = 256ULL * 1024ULL * 1024ULL);
    ~ImagePreloader();

    // Non-blocking cache lookup. Returns nullptr if not yet decoded (or if full-res is required
    // and only a downscaled version is cached).
    std::shared_ptr<const ImageData> try_get(const std::filesystem::path& path, bool require_full_res = false);

    // Synchronous fallback (returns from cache if ready, else loads on calling thread).
    CachedImage get_or_load(const std::filesystem::path& path);

    // High-priority non-blocking load. `max_dim > 0` allows viewport-scaled streaming decode for
    // large PNG/JPEG stills; `max_dim == 0` forces full-resolution decode.
    std::shared_ptr<const ImageData> request_load(const std::filesystem::path& path,
                                                  uint64_t generation,
                                                  int max_dim,
                                                  LoadCallback on_complete);

    // Schedules background decoding for adjacent paths (e.g. idx+1, idx-1).
    // Immediately evicts cached entries outside `keep_paths`.
    void prefetch(const std::vector<std::filesystem::path>& targets,
                  const std::vector<std::filesystem::path>& keep_paths,
                  int max_dim = 0);

    void clear();
    size_t cached_bytes() const;

private:
    struct CacheEntry {
        std::shared_ptr<const ImageData> image;
        size_t bytes = 0;
        uint64_t last_used = 0;
    };

    struct Waiter {
        uint64_t generation = 0;
        LoadCallback callback;
    };

    struct QueueItem {
        std::filesystem::path path;
        std::wstring key;
        int max_dim = 0;
        bool high_priority = false;
    };

    static std::wstring normalize_key(const std::filesystem::path& p);
    void worker_loop();
    void evict_if_needed_locked(const std::vector<std::wstring>& keep_keys);

    size_t max_bytes_;
    mutable std::mutex mtx_;
    std::condition_variable cv_;
    std::unordered_map<std::wstring, CacheEntry> cache_;
    std::unordered_set<std::wstring> in_flight_;
    std::unordered_map<std::wstring, std::vector<Waiter>> waiters_;
    std::deque<QueueItem> queue_;
    std::vector<std::wstring> keep_keys_;
    size_t current_bytes_ = 0;
    uint64_t clock_ = 0;
    bool stop_ = false;
    std::vector<std::thread> workers_;
};

} // namespace viewexer
