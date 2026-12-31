/* Memory management: arena allocator, ref-counted frame pool, allocation stats. */
#ifndef VE_MEMORY_HPP
#define VE_MEMORY_HPP

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace ve {

class Arena {
public:
    explicit Arena(size_t chunk = 1 << 20) : chunk_size_(chunk) {}
    ~Arena() { for (auto *p : chunks_) std::free(p); }

    void *alloc(size_t bytes, size_t align = 16) {
        align = (align + 15) & ~size_t(15);
        if (cur_ + bytes > end_) {
            size_t need = std::max(bytes + align, chunk_size_);
            void *p = std::malloc(need);
            if (!p) throw std::bad_alloc();
            chunks_.push_back((uint8_t *)p);
            cur_ = (uint8_t *)p;
            end_ = cur_ + need;
        }
        uintptr_t a = ((uintptr_t)cur_ + align - 1) & ~uintptr_t(align - 1);
        uint8_t *r = (uint8_t *)a;
        cur_ = r + bytes;
        used_.fetch_add(bytes);
        return r;
    }
    size_t used() const { return used_.load(); }
    void reset() { cur_ = nullptr; end_ = nullptr; }

private:
    size_t chunk_size_;
    std::vector<uint8_t *> chunks_;
    uint8_t *cur_ = nullptr, *end_ = nullptr;
    std::atomic<size_t> used_{0};
};

/** Ref-counted RGBA frame backed by a recyclable buffer pool. */
struct Frame {
    std::shared_ptr<uint8_t[]> data;
    int width = 0, height = 0;
    int64_t pts_us = 0;

    uint8_t *pixels() const { return data.get(); }
    size_t bytes() const { return (size_t)width * height * 4; }
    bool valid() const { return data && width > 0 && height > 0; }
};

class FramePool {
public:
    static FramePool &instance() {
        static FramePool p;
        return p;
    }
    Frame acquire(int w, int h) {
        size_t need = (size_t)w * h * 4;
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::shared_ptr<uint8_t[]>> *bucket = nullptr;
        for (auto &kv : buckets_) if (kv.first == need) { bucket = &kv.second; break; }
        if (bucket && !bucket->empty()) {
            auto ptr = bucket->back();
            bucket->pop_back();
            hits_++;
            return Frame{ptr, w, h, 0};
        }
        allocs_++;
        pool_bytes_ += need;
        return Frame{std::shared_ptr<uint8_t[]>(new uint8_t[need],
                     [this, need](uint8_t *p) { recycle(p, need); }), w, h, 0};
    }
    size_t pool_bytes() const { return pool_bytes_.load(); }
    size_t allocs() const { return allocs_.load(); }
    size_t hits() const { return hits_.load(); }

private:
    void recycle(uint8_t *p, size_t need) {
        std::lock_guard<std::mutex> lk(mu_);
        auto &bucket = buckets_[need];
        if (bucket.size() < 24) bucket.emplace_back(p);
        else { delete[] p; pool_bytes_ -= need; }
    }
    std::mutex mu_;
    std::unordered_map<size_t, std::vector<std::shared_ptr<uint8_t[]>>> buckets_;
    std::atomic<size_t> pool_bytes_{0}, allocs_{0}, hits_{0};
};

inline Frame make_frame(int w, int h) { return FramePool::instance().acquire(w, h); }

template <typename T>
class ObjectPool {
public:
    template <typename... Args>
    std::shared_ptr<T> make(Args &&...args) {
        return std::shared_ptr<T>(new T(std::forward<Args>(args)...), [](T *p) { delete p; });
    }
};

} // namespace ve
#endif
