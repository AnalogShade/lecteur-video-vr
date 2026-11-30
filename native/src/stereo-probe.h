#pragma once

#include "video-format.h"
#include <array>

constexpr unsigned stereoProbeWidth = 160;
constexpr unsigned stereoProbeHeight = 120;

// Returns true when the decoded image provides enough evidence to change the automatic format.
bool inspectStereoFrame(VideoFormat& format, const std::vector<uint8_t>& luma, float packedAspect);
bool applyDecoderStereo(VideoFormat& format, const std::string& mode);

struct ThumbnailView {
    ViewSettings view;
    float packedAspect;
};

class ThumbnailFormatProbe {
public:
    ThumbnailFormatProbe(const fs::path& path, float storageAspect, float displayAspect, const std::string& decoderStereo);
    bool needsFrame() const;
    bool inspect(const std::vector<uint8_t>& luma);
    bool needsAnotherFrame() const;
    ThumbnailView result() const;

private:
    struct Frame {
        std::array<double, 2> match{};
        std::array<bool, 2> distinct{};
        std::array<bool, 2> lenses{};
        bool detail = false, centeredLens = false, sphere = false;
    };
    VideoFormat format_;
    float storageAspect_, displayAspect_;
    std::array<Frame, 2> frames_{};
    size_t count_ = 0;

    Stereo layout(bool requireDistinct) const;
};
