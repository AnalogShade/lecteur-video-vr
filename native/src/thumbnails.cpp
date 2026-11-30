#include "thumbnails.h"
#include "renderer.h"
#include "stereo-probe.h"
#include <mpv/client.h>
#include <mpv/render.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <utility>

namespace {
constexpr const char* previewTimes[] = {"22", "50", "78"};

class ThumbnailDiskCache {
public:
    explicit ThumbnailDiskCache(const fs::path& directory) : directory_(directory) {}

    fs::path key(const fs::path& video) const {
        if (directory_.empty()) return {};
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (!GetFileAttributesExW(video.c_str(), GetFileExInfoStandard, &attributes) ||
            (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
        // Change the seed when the image format, projection, or sampling positions change.
        uint64_t hash = 14695981039346656037ull;
        const auto add = [&](const void* data, size_t bytes) {
            const auto* first = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < bytes; ++i) hash = (hash ^ first[i]) * 1099511628211ull;
        };
        constexpr char version[] = "vr-thumbnails-v2";
        add(version, sizeof(version));
        const auto path = video.lexically_normal().native();
        add(path.data(), path.size() * sizeof(wchar_t));
        add(&attributes.ftCreationTime, sizeof(FILETIME));
        add(&attributes.ftLastWriteTime, sizeof(FILETIME));
        add(&attributes.nFileSizeHigh, sizeof(DWORD));
        add(&attributes.nFileSizeLow, sizeof(DWORD));
        wchar_t name[17]{};
        swprintf_s(name, L"%016llx", static_cast<unsigned long long>(hash));
        return directory_ / name;
    }

    std::shared_ptr<const Thumbnail> load(const fs::path& key, size_t slot) const {
        if (key.empty()) return {};
        const auto file = frameFile(key, slot);
        std::ifstream input(file, std::ios::binary);
        if (!input) return {};
        auto image = std::make_shared<Thumbnail>();
        if (!input.read(reinterpret_cast<char*>(image->pixels.data()), pixelBytes) ||
            input.peek() != std::char_traits<char>::eof()) return {};
        input.close();
        std::error_code error;
        const auto lastUsed = fs::last_write_time(file, error);
        const auto now = fs::file_time_type::clock::now();
        if (!error && now - lastUsed > std::chrono::hours(24)) fs::last_write_time(file, now, error);
        return image;
    }

    void save(const fs::path& key, size_t slot, const Thumbnail& image) {
        if (key.empty()) return;
        std::error_code error;
        fs::create_directories(directory_, error);
        if (error) return;
        const auto file = frameFile(key, slot);
        auto temporary = file;
        temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return;
        output.write(reinterpret_cast<const char*>(image.pixels.data()), pixelBytes);
        output.close();
        if (!output || !MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(temporary, error);
            return;
        }
        if (writes_++ % pruneInterval == 0) prune();
    }

private:
    static constexpr std::streamsize pixelBytes = Thumbnail::width * Thumbnail::height * sizeof(uint32_t);
    static constexpr unsigned pruneInterval = 32;
    const fs::path& directory_;
    unsigned writes_ = 0;

    static fs::path frameFile(fs::path key, size_t slot) {
        key += L"." + std::to_wstring(slot) + L".thumb";
        return key;
    }

    void prune() const {
        struct File { fs::path path; uintmax_t size; fs::file_time_type used; };
        std::vector<File> files;
        uintmax_t bytes = 0;
        std::error_code error;
        for (fs::directory_iterator it(directory_, error), end; !error && it != end; it.increment(error)) {
            const auto& entry = *it;
            const auto name = entry.path().filename().native();
            if (name.size() < 24 || name[16] != L'.' || name[17] < L'0' ||
                name[17] > L'0' + std::size(previewTimes) || name.compare(18, 6, L".thumb") != 0 ||
                name.find_first_not_of(L"0123456789abcdef") < 16) continue;
            std::error_code itemError;
            if (!entry.is_regular_file(itemError) || entry.is_symlink(itemError)) continue;
            const auto size = entry.file_size(itemError);
            if (itemError) continue;
            const auto used = entry.last_write_time(itemError);
            if (itemError) continue;
            if (entry.path().extension() == L".tmp" && fs::file_time_type::clock::now() - used > std::chrono::hours(24)) {
                fs::remove(entry.path(), itemError);
            } else if (name.size() == 24) {
                files.push_back({entry.path(), size, used});
                bytes += size;
            }
        }
        constexpr uintmax_t limit = 128ull * 1024 * 1024 - pruneInterval * pixelBytes;
        if (bytes <= limit) return;
        std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
        for (const auto& file : files) {
            if (bytes <= limit) break;
            if (fs::remove(file.path, error)) bytes -= file.size;
        }
    }
};

struct ThumbnailSource {
    static constexpr int width = 768, height = 432;
    alignas(64) std::array<std::uint32_t, width * height> pixels;
};

class ThumbnailDecoder {
public:
    ~ThumbnailDecoder() {
        if (render_) {
            mpv_render_context_set_update_callback(render_, nullptr, nullptr);
            mpv_render_context_free(render_);
        }
        if (player_) mpv_terminate_destroy(player_);
        if (dll_) FreeLibrary(dll_);
    }

    bool open(const fs::path& path) {
        dll_ = LoadLibraryExW(L"libmpv-2.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll_) return false;
#define LOAD_MPV(name) name = reinterpret_cast<decltype(name)>(GetProcAddress(dll_, #name)); if (!name) return false;
        LOAD_MPV(mpv_create)
        LOAD_MPV(mpv_initialize)
        LOAD_MPV(mpv_set_option_string)
        LOAD_MPV(mpv_command_async)
        LOAD_MPV(mpv_get_property)
        LOAD_MPV(mpv_free)
        LOAD_MPV(mpv_wait_event)
        LOAD_MPV(mpv_terminate_destroy)
        LOAD_MPV(mpv_render_context_create)
        LOAD_MPV(mpv_render_context_free)
        LOAD_MPV(mpv_render_context_set_update_callback)
        LOAD_MPV(mpv_render_context_update)
        LOAD_MPV(mpv_render_context_render)
#undef LOAD_MPV
        player_ = mpv_create();
        if (!player_) return false;
        const char* options[][2] = {
            {"config", "no"}, {"vo", "libmpv"}, {"idle", "yes"}, {"keep-open", "yes"},
            {"audio", "no"}, {"sub", "no"}, {"osd-level", "0"},
            {"pause", "yes"}, {"start", "5%"}, {"hr-seek", "no"}, {"vd-lavc-threads", "1"}, {"keepaspect", "no"},
            {"sws-scaler", "bilinear"},
            {"demuxer-readahead-secs", "0"}, {"demuxer-max-bytes", "2MiB"}, {"cache", "no"},
            {"load-scripts", "no"}, {"autoload-files", "no"}, {"ytdl", "no"}, {"network-timeout", "3"},
            {"audio-file-auto", "no"}, {"sub-auto", "no"}, {"cover-art-auto", "no"}
        };
        for (const auto& option : options) mpv_set_option_string(player_, option[0], option[1]);
        // Avoid the zimg chroma-alignment assertion when scaling cropped or odd-width frames.
        if (mpv_set_option_string(player_, "sws-allow-zimg", "no") < 0) return false;
        if (mpv_initialize(player_) < 0) return false;
        mpv_render_param params[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_SW)}, {}};
        if (mpv_render_context_create(&render_, player_, params) < 0) return false;
        mpv_render_context_set_update_callback(render_, [](void* data) {
            static_cast<ThumbnailDecoder*>(data)->frameChanged_ = true;
        }, this);
        const auto filename = path.u8string();
        const char* command[] = {"loadfile", filename.c_str(), nullptr};
        return mpv_command_async(player_, 0, command) >= 0;
    }

    float storageAspect() const {
        int64_t width = 0, height = 0;
        mpv_get_property(player_, "video-params/w", MPV_FORMAT_INT64, &width);
        mpv_get_property(player_, "video-params/h", MPV_FORMAT_INT64, &height);
        return width > 0 && height > 0 ? static_cast<float>(width) / height : 16.f / 9.f;
    }

    float displayAspect(float fallback) const {
        double value = 0;
        mpv_get_property(player_, "video-params/aspect", MPV_FORMAT_DOUBLE, &value);
        return std::isfinite(value) && value > 0 ? static_cast<float>(value) : fallback;
    }

    std::string stereo() const {
        char* value = nullptr;
        if (mpv_get_property(player_, "video-params/stereo-in", MPV_FORMAT_STRING, &value) < 0 || !value)
            return {};
        std::string mode(value);
        mpv_free(value);
        return mode;
    }

    template<class StillVisible>
    bool frame(ThumbnailSource& image, StillVisible stillVisible, const char* percent = nullptr, bool exact = true) {
        if (percent) {
            frameChanged_.exchange(false);
            mpv_render_context_update(render_);
            const char* command[] = {"seek", percent, exact ? "absolute-percent+exact" : "absolute-percent+keyframes", nullptr};
            if (mpv_command_async(player_, 0, command) < 0) return false;
        }
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(!percent ? 4000 : exact ? 2000 : 1200);
        bool ready = false, seeking = false, framePending = false;
        while (std::chrono::steady_clock::now() < deadline && stillVisible()) {
            const auto* event = mpv_wait_event(player_, .02);
            if (event->event_id == MPV_EVENT_END_FILE || event->event_id == MPV_EVENT_SHUTDOWN ||
                (event->event_id == MPV_EVENT_COMMAND_REPLY && event->error < 0)) break;
            if (!percent && event->event_id == MPV_EVENT_FILE_LOADED) ready = true;
            if (percent && event->event_id == MPV_EVENT_SEEK) {
                seeking = true;
                framePending = false;
            }
            if (seeking && event->event_id == MPV_EVENT_PLAYBACK_RESTART) ready = true;
            if (frameChanged_.exchange(false) && (mpv_render_context_update(render_) & MPV_RENDER_UPDATE_FRAME))
                framePending = true;
            if (!ready || !framePending) continue;
            int size[] = {ThumbnailSource::width, ThumbnailSource::height};
            size_t stride = ThumbnailSource::width * sizeof(std::uint32_t);
            char format[] = "bgr0";
            int block = 0;
            mpv_render_param params[] = {
                {MPV_RENDER_PARAM_SW_SIZE, size}, {MPV_RENDER_PARAM_SW_FORMAT, format},
                {MPV_RENDER_PARAM_SW_STRIDE, &stride}, {MPV_RENDER_PARAM_SW_POINTER, image.pixels.data()},
                {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block}, {}
            };
            return mpv_render_context_render(render_, params) >= 0;
        }
        return false;
    }

private:
    HMODULE dll_ = nullptr;
    mpv_handle* player_ = nullptr;
    mpv_render_context* render_ = nullptr;
    std::atomic<bool> frameChanged_{false};
#define MPV_FUNCTION(name) decltype(&::name) name = nullptr;
    MPV_FUNCTION(mpv_create)
    MPV_FUNCTION(mpv_initialize)
    MPV_FUNCTION(mpv_set_option_string)
    MPV_FUNCTION(mpv_command_async)
    MPV_FUNCTION(mpv_get_property)
    MPV_FUNCTION(mpv_free)
    MPV_FUNCTION(mpv_wait_event)
    MPV_FUNCTION(mpv_terminate_destroy)
    MPV_FUNCTION(mpv_render_context_create)
    MPV_FUNCTION(mpv_render_context_free)
    MPV_FUNCTION(mpv_render_context_set_update_callback)
    MPV_FUNCTION(mpv_render_context_update)
    MPV_FUNCTION(mpv_render_context_render)
#undef MPV_FUNCTION
};

std::vector<uint8_t> thumbnailLuma(const ThumbnailSource& frame) {
    std::vector<uint8_t> luma(stereoProbeWidth * stereoProbeHeight);
    for (unsigned y = 0; y < stereoProbeHeight; ++y) {
        for (unsigned x = 0; x < stereoProbeWidth; ++x) {
            const unsigned sx = (2 * x + 1) * ThumbnailSource::width / (2 * stereoProbeWidth);
            const unsigned sy = (2 * y + 1) * ThumbnailSource::height / (2 * stereoProbeHeight);
            const auto pixel = frame.pixels[sy * ThumbnailSource::width + sx];
            luma[y * stereoProbeWidth + x] = static_cast<uint8_t>(
                (54 * ((pixel >> 16) & 255) + 183 * ((pixel >> 8) & 255) + 19 * (pixel & 255)) >> 8);
        }
    }
    return luma;
}

std::shared_ptr<const Thumbnail> flatThumbnail(const ThumbnailSource& source, const ThumbnailView& format) {
    auto result = std::make_shared<Thumbnail>();
    int sourceWidth = ThumbnailSource::width, sourceHeight = ThumbnailSource::height;
    int sourceLeft = 0, sourceTop = 0;
    float aspect = format.packedAspect;
    if (format.view.stereo == Stereo::SideBySide) {
        sourceWidth /= 2;
        aspect *= .5f;
        if (format.view.swapEyes) sourceLeft = sourceWidth;
    } else if (format.view.stereo == Stereo::TopBottom) {
        sourceHeight /= 2;
        aspect *= 2.f;
        if (format.view.swapEyes) sourceTop = sourceHeight;
    }
    const float scale = std::min(float(Thumbnail::width) / aspect, float(Thumbnail::height));
    const int width = std::clamp(int(std::round(aspect * scale)), 1, Thumbnail::width);
    const int height = std::clamp(int(std::round(scale)), 1, Thumbnail::height);
    const int left = (Thumbnail::width - width) / 2, top = (Thumbnail::height - height) / 2;
    for (int y = 0; y < height; ++y) {
        const int sy = sourceTop + (2 * y + 1) * sourceHeight / (2 * height);
        for (int x = 0; x < width; ++x) {
            const int sx = sourceLeft + (2 * x + 1) * sourceWidth / (2 * width);
            result->pixels[(top + y) * Thumbnail::width + left + x] = source.pixels[sy * ThumbnailSource::width + sx];
        }
    }
    return result;
}

class ThumbnailProjector {
public:
    ThumbnailProjector() {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = ThumbnailSource::width;
        desc.Height = ThumbnailSource::height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const auto device = renderer_.device();
        checked(device->CreateTexture2D(&desc, nullptr, &packed_), "Image source de la miniature");
        checked(device->CreateShaderResourceView(packed_.Get(), nullptr, &source_), "Texture source de la miniature");
        desc.Width = Thumbnail::width;
        desc.Height = Thumbnail::height;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        checked(device->CreateTexture2D(&desc, nullptr, &projected_), "Image projetée de la miniature");
        checked(device->CreateRenderTargetView(projected_.Get(), nullptr, &target_), "Surface de la miniature");
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        checked(device->CreateTexture2D(&desc, nullptr, &staging_), "Lecture de la miniature");
    }

    std::shared_ptr<const Thumbnail> draw(const ThumbnailSource& raw, float aspect, const ViewSettings& view) {
        const auto context = renderer_.context();
        context->UpdateSubresource(packed_.Get(), 0, nullptr, raw.pixels.data(), ThumbnailSource::width * 4, 0);
        Camera camera;
        constexpr float outputAspect = float(Thumbnail::width) / Thumbnail::height;
        const float horizontal = std::min(80.f, fieldOfView(view));
        const float vertical = std::min(80.f, view.verticalFov);
        camera.right = std::min(std::tan(XMConvertToRadians(horizontal * .5f)),
            outputAspect * std::tan(XMConvertToRadians(vertical * .5f)));
        camera.left = -camera.right;
        camera.top = camera.right / outputAspect;
        camera.bottom = -camera.top;
        XMStoreFloat4(&camera.rotation,
            XMQuaternionRotationRollPitchYaw(XMConvertToRadians(view.centerPitch), -XMConvertToRadians(view.centerYaw), 0));
        renderer_.drawVideo(target_.Get(), Thumbnail::width, Thumbnail::height, camera, source_.Get(),
            aspect, view, {0, 0, 0, 1}, 0, false);
        context->CopyResource(staging_.Get(), projected_.Get());
        auto result = std::make_shared<Thumbnail>();
        D3D11_MAPPED_SUBRESOURCE map{};
        checked(context->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map), "Lecture des pixels de la miniature");
        const auto* row = static_cast<const uint8_t*>(map.pData);
        for (int y = 0; y < Thumbnail::height; ++y) {
            std::memcpy(result->pixels.data() + y * Thumbnail::width, row, Thumbnail::width * 4);
            row += map.RowPitch;
        }
        context->Unmap(staging_.Get(), 0);
        return result;
    }

private:
    Renderer renderer_;
    ComPtr<ID3D11Texture2D> packed_, projected_, staging_;
    ComPtr<ID3D11ShaderResourceView> source_;
    ComPtr<ID3D11RenderTargetView> target_;
};
}

Thumbnails::Thumbnails(fs::path diskDirectory) : diskDirectory_(std::move(diskDirectory)) {}

Thumbnails::~Thumbnails() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void Thumbnails::reset() {
    std::lock_guard lock(mutex_);
    ++generation_;
    visible_.clear();
    indices_.clear();
    cache_.clear();
    hoverIndex_ = previewIndex_ = -1;
    preview_.clear();
    previewFinished_ = false;
    changed_ = false;
}

void Thumbnails::show(const std::vector<int>& indices, const std::vector<LibraryEntry>& entries) {
    std::lock_guard lock(mutex_);
    if (indices == indices_) return;
    indices_ = indices;
    visible_.clear();
    ++revision_;
    for (const int index : indices_) {
        const auto& entry = entries[index];
        if (entry.folder || !Library::isVideo(entry.path)) continue;
        visible_.push_back({index, entry.path});
        const auto cached = cache_.find(index);
        if (cached != cache_.end()) cached->second.lastVisible = revision_;
    }
    if (!visible_.empty() && !worker_.joinable())
        worker_ = std::thread(&Thumbnails::run, this);
    wake_.notify_one();
}

void Thumbnails::hover(int index) {
    std::lock_guard lock(mutex_);
    if (index == hoverIndex_) return;
    hoverIndex_ = index;
    ++hoverRevision_;
    if (index >= 0 && previewIndex_ != index) {
        previewIndex_ = index;
        preview_.clear();
        previewFinished_ = false;
    }
    wake_.notify_one();
}

std::shared_ptr<const Thumbnail> Thumbnails::get(int index, unsigned frame) const {
    std::lock_guard lock(mutex_);
    if (frame && index == hoverIndex_ && !preview_.empty()) {
        const auto slot = frame % (preview_.size() + 1);
        if (slot) return preview_[slot - 1];
    }
    const auto cached = cache_.find(index);
    return cached == cache_.end() ? nullptr : cached->second.image;
}

bool Thumbnails::changed() {
    std::lock_guard lock(mutex_);
    return std::exchange(changed_, false);
}

bool Thumbnails::wanted(int index) const {
    return std::any_of(visible_.begin(), visible_.end(), [index](const Request& request) { return request.index == index; });
}

bool Thumbnails::previewPending() const {
    return hoverIndex_ >= 0 && !previewFinished_ && wanted(hoverIndex_);
}

void Thumbnails::rememberPoster(int index, std::shared_ptr<const Thumbnail> image) {
    constexpr size_t cacheLimit = 128;
    if (cache_.size() >= std::max(cacheLimit, visible_.size())) {
        const auto oldest = std::min_element(cache_.begin(), cache_.end(),
            [](const auto& a, const auto& b) { return a.second.lastVisible < b.second.lastVisible; });
        cache_.erase(oldest);
    }
    changed_ |= static_cast<bool>(image);
    cache_.emplace(index, Cached{std::move(image), revision_});
}

void Thumbnails::run() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ThumbnailDiskCache disk(diskDirectory_);
    std::unique_ptr<ThumbnailProjector> projector;
    bool projectionAvailable = true;
    const auto makeImage = [&](const ThumbnailSource& source, const ThumbnailView& format) {
        if (format.view.projection != Projection::Flat && projectionAvailable) {
            try {
                if (!projector) projector = std::make_unique<ThumbnailProjector>();
                return projector->draw(source, format.packedAspect, format.view);
            } catch (const std::exception&) {
                projector.reset();
                projectionAvailable = false;
            }
        }
        return flatThumbnail(source, format);
    };

    std::unique_lock lock(mutex_);
    while (!stopping_) {
        const bool preview = previewPending();
        const auto next = std::find_if(visible_.begin(), visible_.end(), [&](const Request& request) {
            return preview ? request.index == hoverIndex_ : cache_.find(request.index) == cache_.end();
        });
        if (next == visible_.end()) {
            wake_.wait(lock);
            continue;
        }
        const auto request = *next;
        const auto generation = generation_;
        const auto hoverRevision = hoverRevision_;
        const auto cached = cache_.find(request.index);
        bool needPoster = cached == cache_.end();
        auto sample = preview_.size();
        const auto current = [&] {
            return !stopping_ && generation == generation_ && wanted(request.index) &&
                (preview ? hoverRevision == hoverRevision_ : !previewPending());
        };
        const auto stillWanted = [&] {
            std::lock_guard guard(mutex_);
            return current();
        };
        const auto publishPoster = [&](const std::shared_ptr<const Thumbnail>& image) {
            std::lock_guard guard(mutex_);
            if (!current()) return false;
            rememberPoster(request.index, image);
            needPoster = false;
            return true;
        };
        const auto publishSample = [&](const std::shared_ptr<const Thumbnail>& image) {
            std::lock_guard guard(mutex_);
            if (!current()) return false;
            preview_.push_back(image);
            changed_ = true;
            return true;
        };
        lock.unlock();

        try {
            const auto key = disk.key(request.path);
            if (needPoster) {
                if (auto image = disk.load(key, 0)) publishPoster(image);
            }
            if (preview) {
                for (; sample < std::size(previewTimes) && stillWanted(); ++sample) {
                    const auto image = disk.load(key, sample + 1);
                    if (!image || !publishSample(image)) break;
                }
            }
            if ((needPoster || (preview && sample < std::size(previewTimes))) && stillWanted()) {
                ThumbnailDecoder decoder;
                auto source = std::make_unique<ThumbnailSource>();
                if (decoder.open(request.path) && decoder.frame(*source, stillWanted)) {
                    const float aspect = decoder.storageAspect();
                    ThumbnailFormatProbe probe(request.path, aspect, decoder.displayAspect(aspect), decoder.stereo());
                    if (probe.needsFrame()) {
                        probe.inspect(thumbnailLuma(*source));
                        if (probe.needsAnotherFrame() && stillWanted()) {
                            auto later = std::make_unique<ThumbnailSource>();
                            if (decoder.frame(*later, stillWanted, "42", false) && probe.inspect(thumbnailLuma(*later)))
                                source.swap(later);
                        }
                    }
                    const auto format = probe.result();
                    const auto save = [&](size_t slot, const Thumbnail& image) {
                        if (format.view.projection == Projection::Flat || projectionAvailable) disk.save(key, slot, image);
                    };
                    if (needPoster && stillWanted()) {
                        const auto image = makeImage(*source, format);
                        if (publishPoster(image)) save(0, *image);
                    }
                    if (preview) {
                        for (; sample < std::size(previewTimes) && stillWanted(); ++sample) {
                            if (auto image = disk.load(key, sample + 1)) {
                                if (!publishSample(image)) break;
                                continue;
                            }
                            if (!decoder.frame(*source, stillWanted, previewTimes[sample]) || !stillWanted()) break;
                            const auto image = makeImage(*source, format);
                            if (!publishSample(image)) break;
                            save(sample + 1, *image);
                        }
                    }
                }
            }
        } catch (const std::exception&) {
            // Keep an unreadable file's placeholder and continue with the next video.
        }
        lock.lock();
        if (!current()) continue;
        if (needPoster) rememberPoster(request.index, nullptr);
        if (preview) previewFinished_ = true;
    }
}
