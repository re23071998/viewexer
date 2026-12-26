#include "preloader.h"

#include <algorithm>
#include <cwctype>

namespace viewexer {

ImagePreloader::ImagePreloader(size_t max_cache_bytes)
    : max_bytes_(max_cache_bytes) {
    // Single background decode worker avoids 3x simultaneous transient decode buffers
    // (~300 MB spikes on 4K/8K PNGs) and prevents HDD head thrashing.
    workers_.emplace_back(&ImagePreloader::worker_loop, this);
}

ImagePreloader::~ImagePreloader() {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        stop_ = true;
    }
    cv_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
}

std::wstring ImagePreloader::normalize_key(const std::filesystem::path& p) {
    std::wstring s = p.wstring();
    for (wchar_t& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::shared_ptr<const ImageData> ImagePreloader::try_get(const std::filesystem::path& path,
                                                         bool require_full_res) {
    const std::wstring key = normalize_key(path);
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = cache_.find(key);
    if (it != cache_.end()) {
        if (require_full_res && it->second.image && it->second.image->is_downscaled) {
            return nullptr;
        }
        it->second.last_used = ++clock_;
        return it->second.image;
    }
    return nullptr;
}

CachedImage ImagePreloader::get_or_load(const std::filesystem::path& path) {
    if (auto hit = try_get(path)) {
        return {std::move(hit), {}};
    }

    LoadResult res = load_image_file(path);
    if (!res.image) {
        return {nullptr, std::move(res.error)};
    }

    auto sp = std::make_shared<ImageData>(std::move(*res.image));
    const size_t bytes = sp->memory_bytes();
    const std::wstring key = normalize_key(path);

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

std::shared_ptr<const ImageData> ImagePreloader::request_load(const std::filesystem::path& path,
                                                              uint64_t generation,
                                                              int max_dim,
                                                              LoadCallback on_complete) {
    const std::wstring key = normalize_key(path);
    const bool want_full = (max_dim <= 0);
    std::lock_guard<std::mutex> lock(mtx_);

    auto it = cache_.find(key);
    if (it != cache_.end()) {
        if (!want_full || (it->second.image && !it->second.image->is_downscaled)) {
            it->second.last_used = ++clock_;
            return it->second.image;
        }
    }

    if (on_complete) {
        waiters_[key].push_back({generation, std::move(on_complete)});
    }

    // If a worker is already decoding this exact file, attach unless we specifically need full-res
    // and the in-flight decode might be downscaled.
    if (!want_full && in_flight_.find(key) != in_flight_.end()) {
        return nullptr;
    }

    // Promote existing queued item to front, or push a new high-priority item at front.
    for (auto qit = queue_.begin(); qit != queue_.end(); ++qit) {
        if (qit->key == key) {
            QueueItem item = std::move(*qit);
            item.high_priority = true;
            if (want_full) item.max_dim = 0;
            queue_.erase(qit);
            queue_.push_front(std::move(item));
            cv_.notify_one();
            return nullptr;
        }
    }

    queue_.push_front(QueueItem{path, key, max_dim, true});
    cv_.notify_one();
    return nullptr;
}

void ImagePreloader::prefetch(const std::vector<std::filesystem::path>& targets,
                              const std::vector<std::filesystem::path>& keep_paths,
                              int max_dim) {
    std::lock_guard<std::mutex> lock(mtx_);
    keep_keys_.clear();
    keep_keys_.reserve(keep_paths.size());
    for (const auto& kp : keep_paths) {
        keep_keys_.push_back(normalize_key(kp));
    }

    // Drop stale low-priority prefetches while preserving any active high-priority loads.
    queue_.erase(
        std::remove_if(queue_.begin(), queue_.end(), [](const QueueItem& q) { return !q.high_priority; }),
        queue_.end());

    for (const auto& t : targets) {
        const std::wstring k = normalize_key(t);
        if (cache_.find(k) != cache_.end() || in_flight_.find(k) != in_flight_.end()) {
            continue;
        }
        // Skip background prefetching huge files (>24 MiB on disk, e.g. 8K/16K EXR & 8K PNG)
        // whose uncompressed buffers wouldn't fit in the cache anyway—avoids 1+ GB transient RAM spikes
        // and keeps HDD/CPU bandwidth free for the active image.
        std::error_code ec;
        const auto fsize = std::filesystem::file_size(t, ec);
        if (!ec && fsize > 24ULL * 1024ULL * 1024ULL) {
            continue;
        }
        bool already_queued = false;
        for (const auto& q : queue_) {
            if (q.key == k) {
                already_queued = true;
                break;
            }
        }
        if (!already_queued) {
            queue_.push_back(QueueItem{t, k, max_dim, false});
        }
    }

    evict_if_needed_locked(keep_keys_);
    if (!queue_.empty()) {
        cv_.notify_all();
    }
}

void ImagePreloader::clear() {
    std::lock_guard<std::mutex> lock(mtx_);
    queue_.clear();
    waiters_.clear();
    cache_.clear();
    keep_keys_.clear();
    current_bytes_ = 0;
}

size_t ImagePreloader::cached_bytes() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return current_bytes_;
}

void ImagePreloader::evict_if_needed_locked(const std::vector<std::wstring>& keep_keys) {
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
        QueueItem item;
        {
            std::unique_lock<std::mutex> lock(mtx_);
            cv_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_) return;

            item = std::move(queue_.front());
            queue_.pop_front();

            const bool want_full = (item.max_dim <= 0);
            auto cit = cache_.find(item.key);
            const bool already_good = (cit != cache_.end()) &&
                (!want_full || (cit->second.image && !cit->second.image->is_downscaled));
            if (already_good || (!want_full && in_flight_.find(item.key) != in_flight_.end())) {
                continue;
            }
            in_flight_.insert(item.key);
        }

        LoadResult res = load_image_file(item.path, item.max_dim);
        std::shared_ptr<const ImageData> sp;
        std::string err;
        if (res.image) {
            sp = std::make_shared<ImageData>(std::move(*res.image));
        } else {
            err = std::move(res.error);
        }

        std::vector<Waiter> ready_waiters;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            in_flight_.erase(item.key);

            if (sp) {
                const size_t bytes = sp->memory_bytes();
                const bool is_kept = keep_keys_.empty() ||
                    std::find(keep_keys_.begin(), keep_keys_.end(), item.key) != keep_keys_.end();
                if (bytes <= max_bytes_ && (is_kept || waiters_.find(item.key) != waiters_.end())) {
                    auto& entry = cache_[item.key];
                    current_bytes_ -= entry.bytes;
                    entry.image = sp;
                    entry.bytes = bytes;
                    entry.last_used = ++clock_;
                    current_bytes_ += bytes;
                    evict_if_needed_locked(keep_keys_);
                }
            }

            auto wit = waiters_.find(item.key);
            if (wit != waiters_.end()) {
                ready_waiters = std::move(wit->second);
                waiters_.erase(wit);
            }
        }

        for (auto& w : ready_waiters) {
            if (w.callback) {
                w.callback(w.generation, CachedImage{sp, err});
            }
        }
    }
}

} // namespace viewexer
