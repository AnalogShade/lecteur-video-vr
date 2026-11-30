#include "stereo-probe.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
struct Tile {
    const std::vector<uint8_t>& pixels;
    int left, top, width, height;
    double at(int x, int y) const { return pixels[(top + y) * stereoProbeWidth + left + x]; }
};

double patch(const Tile& left, const Tile& right, int cx, int cy, int dx, int dy, bool compareBrightness) {
    double sumL = 0, sumR = 0, ll = 0, rr = 0, lr = 0;
    constexpr int n = 64;
    for (int y = -4; y < 4; ++y) for (int x = -4; x < 4; ++x) {
        const double a = left.at(cx + x, cy + y);
        const double b = right.at(cx + x + dx, cy + y + dy);
        sumL += a;
        sumR += b;
        ll += a * a;
        rr += b * b;
        lr += a * b;
    }
    if (compareBrightness && std::abs(sumL - sumR) > 34. * n) return -1.;
    ll -= sumL * sumL / n;
    rr -= sumR * sumR / n;
    if (std::min(ll, rr) < 900.) return -1.;
    return (lr - sumL * sumR / n) / std::sqrt(ll * rr);
}

double match(const Tile& left, const Tile& right, int horizontal = 5, int vertical = 1, bool preview = false) {
    double votes = 0;
    int usable = 0;
    const int xMargin = horizontal + 5, yMargin = vertical + 5;
    for (int y = 1; y <= 5; ++y) for (int x = 1; x <= 6; ++x) {
        const int cx = xMargin + (left.width - 2 * xMargin) * x / 7;
        const int cy = yMargin + (left.height - 2 * yMargin) * y / 6;
        double best = -1.;
        for (int dy = -vertical; dy <= vertical; ++dy) for (int dx = -horizontal; dx <= horizontal; ++dx)
            best = std::max(best, patch(left, right, cx, cy, dx, dy, preview));
        if (best > -.99) {
            ++usable;
            votes += std::clamp((best - .4) / .6, 0., 1.);
        }
    }
    return usable >= (preview ? 9 : 12) ? votes / usable : 0.;
}

bool viewsDiffer(const Tile& first, const Tile& second) {
    // A logo duplicated in both halves can look like a lens circle, but supplies no stereo evidence.
    int changed = 0, total = 0;
    double difference = 0;
    for (int y = 8; y < first.height - 8; y += 2) {
        for (int x = 8; x < first.width - 8; x += 2) {
            const auto delta = std::abs(first.at(x, y) - second.at(x, y));
            changed += delta >= 5.;
            difference += delta;
            ++total;
        }
    }
    return changed * 10 >= total && difference >= 2. * total;
}

bool stereoScore(double leftRight, double topBottom, double threshold) {
    return std::max(leftRight, topBottom) >= threshold && std::abs(leftRight - topBottom) >= .16;
}

bool lensCircle(const Tile& tile) {
    int darkCorners = 0, brightInside = 0;
    for (int x : {7, 13, 87, 93}) for (int y : {7, 13, 87, 93}) {
        darkCorners += tile.at(x * tile.width / 100, y * tile.height / 100) < 14;
    }
    for (int x : {24, 40, 60, 76}) for (int y : {24, 40, 60, 76}) {
        brightInside += tile.at(x * tile.width / 100, y * tile.height / 100) > 34;
    }
    return darkCorners >= 14 && brightInside >= 9;
}

bool near(float value, float expected) { return std::abs(value / expected - 1.f) < .055f; }

bool around(float value, float expected, float tolerance = .12f) {
    return std::abs(value / expected - 1.f) < tolerance;
}

double eyeMatch(const Tile& first, const Tile& second) {
    const auto narrow = match(first, second, 6, 2, true);
    if (narrow >= .74) return narrow;
    return std::max(narrow, match(first, second, 13, 5, true));
}

bool hasDetail(const Tile& tile) {
    int details = 0;
    for (int y = 4; y < tile.height - 4; y += 4) {
        for (int x = 4; x < tile.width - 4; x += 4) {
            details += std::abs(tile.at(x + 2, y) - tile.at(x - 2, y)) >= 9. ||
                std::abs(tile.at(x, y + 2) - tile.at(x, y - 2)) >= 9.;
        }
    }
    return details >= 24;
}

bool roundLens(const Tile& tile, float aspect) {
    if (aspect < .68f || aspect > 1.55f) return false;
    std::array<int, 4> outer{}, dark{};
    int inside = 0, lit = 0;
    for (int y = 1; y < tile.height; y += 2) {
        for (int x = 1; x < tile.width; x += 2) {
            const float nx = (2.f * x / tile.width - 1.f) * std::max(aspect, 1.f);
            const float ny = (2.f * y / tile.height - 1.f) / std::min(aspect, 1.f);
            const float radius = nx * nx + ny * ny;
            if (radius < .81f * .81f) {
                lit += tile.at(x, y) > 33.;
                ++inside;
            } else if (radius > 1.14f * 1.14f) {
                const int corner = (nx > 0.f) + 2 * (ny > 0.f);
                dark[corner] += tile.at(x, y) < 23.;
                ++outer[corner];
            }
        }
    }
    if (!inside || lit * 2 < inside) return false;
    for (size_t i = 0; i < outer.size(); ++i)
        if (!outer[i] || dark[i] * 8 < outer[i] * 7) return false;
    return true;
}

bool wrapsAtEdges(const Tile& tile) {
    double seam = 0., inner = 0., texture = 0.;
    int rows = 0;
    for (int y = tile.height / 6; y < 5 * tile.height / 6; y += 2) {
        seam += std::abs(tile.at(0, y) - tile.at(tile.width - 1, y));
        inner += std::abs(tile.at(0, y) - tile.at(1, y)) +
            std::abs(tile.at(tile.width - 2, y) - tile.at(tile.width - 1, y));
        texture += std::abs(tile.at(0, y) - tile.at(0, y - 2)) +
            std::abs(tile.at(tile.width - 1, y) - tile.at(tile.width - 1, y - 2));
        ++rows;
    }
    return texture > 10. * rows && seam < 1.15 * inner + 2. * rows;
}

float eyeFraction(Stereo layout) {
    if (layout == Stereo::SideBySide) return .5f;
    if (layout == Stereo::TopBottom) return 2.f;
    return 1.f;
}

constexpr std::array<Stereo, 2> packedLayouts{Stereo::SideBySide, Stereo::TopBottom};
}

bool applyDecoderStereo(VideoFormat& format, const std::string& mode) {
    if (format.layoutKnown) return false;
    auto& view = format.view;
    if (mode == "sbs2l" || mode == "sbs2r") {
        view.stereo = Stereo::SideBySide;
        view.swapEyes = mode == "sbs2r";
    } else if (mode == "ab2l" || mode == "ab2r") {
        view.stereo = Stereo::TopBottom;
        view.swapEyes = mode == "ab2r";
    } else return false;
    format.layoutKnown = true;
    return true;
}

bool inspectStereoFrame(VideoFormat& format, const std::vector<uint8_t>& luma, float packedAspect) {
    if (luma.size() != stereoProbeWidth * stereoProbeHeight || (format.layoutKnown && format.projectionKnown)) return false;
    constexpr int w = stereoProbeWidth, h = stereoProbeHeight;
    const Tile left{luma, 0, 0, w / 2, h}, right{luma, w / 2, 0, w / 2, h};
    const Tile top{luma, 0, 0, w, h / 2}, bottom{luma, 0, h / 2, w, h / 2};
    auto& view = format.view;
    bool changed = false;
    if (!format.layoutKnown) {
        const bool sideDistinct = viewsDiffer(left, right), stackDistinct = viewsDiffer(top, bottom);
        const bool sideGeometry = near(packedAspect, 2.f) || near(packedAspect, 4.f);
        const bool stackGeometry = near(packedAspect, .5f) || near(packedAspect, 1.f);
        double side = sideDistinct ? match(left, right) : 0.;
        double stack = stackDistinct ? match(top, bottom) : 0.;
        const bool narrowGeometry = side > stack ? sideGeometry : stackGeometry;
        if (!stereoScore(side, stack, narrowGeometry ? .60 : .70)) {
            if (!sideGeometry && !stackGeometry) return false;
            side = sideDistinct ? match(left, right, 14, 3) : 0.;
            stack = stackDistinct ? match(top, bottom, 14, 3) : 0.;
            const bool wideGeometry = side > stack ? sideGeometry : stackGeometry;
            if (!wideGeometry || !stereoScore(side, stack, .58)) return false;
        }
        view.stereo = side > stack ? Stereo::SideBySide : Stereo::TopBottom;
        format.layoutKnown = changed = true;
    }
    if (!format.projectionKnown && (view.stereo == Stereo::SideBySide || view.stereo == Stereo::TopBottom)) {
        const bool horizontal = view.stereo == Stereo::SideBySide;
        if (!(horizontal ? viewsDiffer(left, right) : viewsDiffer(top, bottom))) return changed;
        const float perEye = horizontal ? packedAspect * .5f : packedAspect * 2.f;
        if (perEye >= .75f && perEye <= 1.35f &&
            (horizontal ? lensCircle(left) && lensCircle(right) : lensCircle(top) && lensCircle(bottom))) {
            view.projection = Projection::Fisheye180;
        } else if (view.projection == Projection::Flat) {
            if (near(perEye, 1.f)) view.projection = Projection::Equirect180;
            else if (near(perEye, 2.f)) view.projection = Projection::Equirect360;
        }
        format.projectionKnown = true;
        changed = true;
    }
    return changed;
}

ThumbnailFormatProbe::ThumbnailFormatProbe(const fs::path& path, float storageAspect, float displayAspect,
                                           const std::string& decoderStereo)
    : format_(detectThumbnailFormat(path)), storageAspect_(storageAspect), displayAspect_(displayAspect) {
    if (!format_.layoutTagged) {
        auto decoder = format_;
        decoder.layoutKnown = false;
        if (applyDecoderStereo(decoder, decoderStereo)) {
            if (decoder.view.stereo != format_.view.stereo) decoder.stereoResolution = StereoResolution::Auto;
            format_ = std::move(decoder);
        }
    }
}

bool ThumbnailFormatProbe::needsFrame() const {
    return !format_.layoutKnown || !format_.projectionKnown;
}

bool ThumbnailFormatProbe::inspect(const std::vector<uint8_t>& luma) {
    if (count_ == frames_.size() || luma.size() != stereoProbeWidth * stereoProbeHeight) return false;
    constexpr int w = stereoProbeWidth, h = stereoProbeHeight;
    const Tile frame{luma, 0, 0, w, h};
    const Tile left{luma, 0, 0, w / 2, h}, right{luma, w / 2, 0, w / 2, h};
    const Tile top{luma, 0, 0, w, h / 2}, bottom{luma, 0, h / 2, w, h / 2};
    auto& evidence = frames_[count_++];
    evidence.detail = hasDetail(frame);
    if (!evidence.detail) return false;
    if (!format_.layoutKnown) {
        evidence.match = {eyeMatch(left, right), eyeMatch(top, bottom)};
        evidence.distinct = {viewsDiffer(left, right), viewsDiffer(top, bottom)};
    }
    if (!format_.projectionKnown) {
        const float sbs = .5f * storageAspect_;
        const float tb = 2.f * storageAspect_;
        evidence.lenses = {roundLens(left, sbs) && roundLens(right, sbs),
                           roundLens(top, tb) && roundLens(bottom, tb)};
        evidence.centeredLens = roundLens(frame, storageAspect_);
        evidence.sphere = around(storageAspect_, 2.f, .08f) && wrapsAtEdges(frame);
    }
    return true;
}

Stereo ThumbnailFormatProbe::layout(bool requireDistinct) const {
    if (format_.layoutKnown) return format_.view.stereo;
    std::array<double, 2> confidence{};
    const auto plausible = [&](size_t i) {
        const auto aspect = storageAspect_ * eyeFraction(packedLayouts[i]);
        return aspect >= .40f && aspect <= 5.f;
    };
    for (size_t i = 0; i < packedLayouts.size(); ++i) {
        if (!plausible(i)) continue;
        unsigned corroborated = 0;
        double sum = 0.;
        for (size_t j = 0; j < count_; ++j) {
            const auto& frame = frames_[j];
            if (frame.lenses[i] && !frame.lenses[1 - i]) confidence[i] = 1.;
            const auto score = frame.match[i];
            const auto margin = score - (plausible(1 - i) ? frame.match[1 - i] : 0.);
            if (score >= .64 && margin >= .18 && (frame.distinct[i] || !requireDistinct))
                confidence[i] = std::max(confidence[i], score);
            if (score >= .53 && margin >= .17) {
                ++corroborated;
                sum += score;
            }
        }
        if (corroborated == 2) confidence[i] = std::max(confidence[i], sum / corroborated);
    }
    if (std::abs(confidence[0] - confidence[1]) < .05) return Stereo::Mono;
    return confidence[0] > confidence[1] ? Stereo::SideBySide : Stereo::TopBottom;
}

bool ThumbnailFormatProbe::needsAnotherFrame() const {
    if (count_ != 1 || !needsFrame()) return false;
    const auto& first = frames_.front();
    if (!first.detail) return true;
    if (format_.view.stereo != Stereo::Mono || layout(true) != Stereo::Mono) return false;
    if (format_.projectionKnown || format_.view.projection != Projection::Flat || first.sphere) return true;
    if (*std::max_element(first.match.begin(), first.match.end()) >= .43) return true;
    for (const auto packing : packedLayouts) {
        const auto perEye = storageAspect_ * eyeFraction(packing);
        if (around(perEye, 1.f) || around(perEye, 2.f)) return true;
    }
    return false;
}

ThumbnailView ThumbnailFormatProbe::result() const {
    auto view = format_.view;
    view.stereo = layout(count_ >= 2 && frames_[1].detail);
    if (!format_.layoutKnown && view.stereo == Stereo::Mono) view.swapEyes = false;
    const float fraction = eyeFraction(view.stereo);
    const float perEye = storageAspect_ * fraction;
    if (!format_.projectionKnown) {
        if (format_.cameraMesh && !view.mesh) view.projection = Projection::Flat;
        const auto fisheye = [&](const Frame& frame) {
            if (view.stereo == Stereo::SideBySide) return frame.lenses[0];
            if (view.stereo == Stereo::TopBottom) return frame.lenses[1];
            return frame.centeredLens;
        };
        if (std::any_of(frames_.begin(), frames_.end(), fisheye)) {
            view.projection = Projection::Fisheye180;
        } else if (view.stereo == Stereo::SideBySide || view.stereo == Stereo::TopBottom) {
            if (view.projection == Projection::Flat && format_.stereoResolution != StereoResolution::Half) {
                if (around(perEye, 1.f, .10f)) view.projection = Projection::Equirect180;
                else if (around(perEye, 2.f, .10f)) view.projection = Projection::Equirect360;
            }
        } else if (view.projection == Projection::Flat && count_ == 2 && frames_[0].sphere && frames_[1].sphere) {
            view.projection = Projection::Equirect360;
        }
    }
    if (view.projection != Projection::Flat) return {view, storageAspect_};
    if (view.stereo == Stereo::Mono || view.stereo == Stereo::Calibrated) return {view, displayAspect_};

    // Display dimensions can describe one eye already, or the two squeezed views can have
    // the aspect ratio of a regular screen (half-SBS / half-TB).
    const bool displayOneEye = around(displayAspect_, perEye, .06f);
    const bool wideScreen = around(storageAspect_, 16.f / 9.f, .07f) || around(storageAspect_, 2.35f, .07f);
    const bool half = format_.stereoResolution == StereoResolution::Half ||
        (format_.stereoResolution == StereoResolution::Auto && wideScreen);
    return {view, (displayOneEye || half) ? displayAspect_ / fraction : displayAspect_};
}
