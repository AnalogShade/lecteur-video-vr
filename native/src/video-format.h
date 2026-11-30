#pragma once
#include "library.h"

enum class StereoResolution { Auto, Half, Full };

struct VideoFormat {
    ViewSettings view;
    bool cameraMesh = false;
    bool layoutKnown = false;
    bool projectionKnown = false;
    bool layoutTagged = false;
    StereoResolution stereoResolution = StereoResolution::Auto;
};

VideoFormat detectFormat(const fs::path& path);
VideoFormat detectThumbnailFormat(const fs::path& path);
const wchar_t* projectionName(Projection mode);
const wchar_t* stereoName(Stereo mode);
