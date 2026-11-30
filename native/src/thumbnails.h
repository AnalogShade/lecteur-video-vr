#pragma once

#include "library.h"
#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>

struct Thumbnail {
    static constexpr int width = 192, height = 108;
    alignas(64) std::array<std::uint32_t, width * height> pixels{};
};

class Thumbnails {
public:
    explicit Thumbnails(fs::path diskDirectory = {});
    ~Thumbnails();
    void reset();
    void show(const std::vector<int>& indices, const std::vector<LibraryEntry>& entries);
    void hover(int index);
    std::shared_ptr<const Thumbnail> get(int index, unsigned frame = 0) const;
    bool changed();

private:
    struct Request { int index; fs::path path; };
    struct Cached { std::shared_ptr<const Thumbnail> image; std::uint64_t lastVisible; };

    const fs::path diskDirectory_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    std::vector<int> indices_;
    std::vector<Request> visible_;
    std::unordered_map<int, Cached> cache_;
    std::vector<std::shared_ptr<const Thumbnail>> preview_;
    std::uint64_t generation_ = 0, revision_ = 0;
    std::uint64_t hoverRevision_ = 0;
    int hoverIndex_ = -1, previewIndex_ = -1;
    bool stopping_ = false, changed_ = false, previewFinished_ = false;

    bool wanted(int index) const;
    bool previewPending() const;
    void rememberPoster(int index, std::shared_ptr<const Thumbnail> image);
    void run();
};
