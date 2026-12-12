#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

struct CameraMesh;
enum class Projection { Flat, Equirect180, Equirect360, Fisheye180, Cubemap, Calibrated };
enum class Stereo { Mono, SideBySide, TopBottom, Calibrated };

struct ViewSettings {
    Projection projection = Projection::Flat;
    Stereo stereo = Stereo::Mono;
    bool swapEyes = false;
    float zoom = 1.f;
    float horizontalFov = 0.f;
    float verticalFov = 180.f;
    float centerYaw = 0.f;
    float centerPitch = 0.f;
    float convergence = 0.f;
    std::shared_ptr<const CameraMesh> mesh;
};

float fieldOfView(const ViewSettings& view);

struct LibraryEntry {
    fs::path path;
    std::wstring label;
    bool folder;
    bool savedVideos = false;
};

class Library {
public:
    Library(fs::path bookmarksFile, fs::path savedVideosFile);
    void open(const fs::path& folder);
    void openSavedVideos();
    void up();
    void toggleBookmark();
    bool currentIsBookmarked() const;
    void toggleSavedVideo(const fs::path& video);
    bool isVideoSaved(const fs::path& video) const;
    bool hasSavedVideos() const { return !savedVideos_.empty(); }
    bool viewingSavedVideos() const { return viewingSavedVideos_; }
    bool browsingFiles() const { return viewingSavedVideos_ || !location_.empty(); }
    void refreshSources();
    const fs::path& location() const { return location_; }
    const std::vector<LibraryEntry>& entries() const {
        return viewingSavedVideos_ ? savedVideoEntries_ : location_.empty() ? sources_ : entries_;
    }
    const std::vector<LibraryEntry>& sources() const { return sources_; }
    static bool isMedia(const fs::path& path);
    static bool isVideo(const fs::path& path);
    static fs::path settingsFile();

private:
    void refreshSavedVideoEntries();

    fs::path location_;
    fs::path bookmarksFile_, savedVideosFile_;
    std::vector<fs::path> bookmarks_, savedVideos_;
    std::vector<LibraryEntry> entries_, sources_, savedVideoEntries_;
    bool viewingSavedVideos_ = false;
};

std::wstring wide(const char* s);
