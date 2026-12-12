#pragma once

#include "platform.h"
#include <algorithm>
#include <cmath>
#include <optional>

namespace VrUi {
constexpr int width = 960;
constexpr int height = 600;
constexpr int rows = 9;
constexpr int firstY = 112;
constexpr int rowStep = 45;
constexpr int rowHeight = 40;
constexpr int margin = 24;
constexpr int sourcesRight = 286;
constexpr int filesLeft = 308;
constexpr float panelWidth = 1.72f;
constexpr float panelHeight = panelWidth * height / width;
constexpr int timelineHeight = 212;
constexpr float timelineWidth = 1.45f;
constexpr int timelineTrackStart = margin + 18;
constexpr int timelineTrackY = 86;
constexpr int volumeTrackStart = 228;
constexpr int volumeTrackEnd = 596;
constexpr int volumeTrackY = 166;
constexpr int muteLeft = 632;
constexpr int muteRight = 796;
constexpr int muteTop = 141;
constexpr int muteBottom = 191;
enum class Surface { None, Full, Timeline };
enum class PanelControl { None, Move, Reset, Resize };

struct PanelLayout {
    XMFLOAT3 position{0, -.12f, -2.f};
    float scale = 1.f;
    XMFLOAT4 orientation{0, 0, 0, 1};
};
constexpr float minPanelScale = .55f;
constexpr float maxPanelScale = 1.75f;

inline PanelLayout boundedPanelLayout(PanelLayout layout) {
    auto& p = layout.position;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(layout.scale))
        return {};
    const auto q = XMLoadFloat4(&layout.orientation);
    const float norm = XMVectorGetX(XMQuaternionLengthSq(q));
    if (!std::isfinite(norm) || norm < .0001f) return {};
    XMStoreFloat4(&layout.orientation, XMQuaternionNormalize(q));
    p.x = std::clamp(p.x, -1.65f, 1.65f);
    p.y = std::clamp(p.y, -1.2f, 1.3f);
    p.z = std::clamp(p.z, -4.5f, -.65f);
    layout.scale = std::clamp(layout.scale, minPanelScale, maxPanelScale);
    return layout;
}

inline void resizePanel(PanelLayout& layout, float delta) {
    const float scale = std::clamp(layout.scale + delta, minPanelScale, maxPanelScale);
    const auto shift = XMVectorScale(XMVectorSet(panelWidth, panelHeight, 0, 0), (scale - layout.scale) * .5f);
    XMStoreFloat3(&layout.position, XMVectorAdd(XMLoadFloat3(&layout.position),
        XMVector3Rotate(shift, XMLoadFloat4(&layout.orientation))));
    layout.scale = scale;
}

inline PanelLayout dragMousePanel(PanelLayout layout, PanelControl control, float dx, float dy, unsigned keys) {
    if (control == PanelControl::Resize) {
        resizePanel(layout, (dx * width - dy * height) / (width * width + height * height));
    } else if (keys & (MK_CONTROL | MK_SHIFT)) {
        const bool ctrl = (keys & MK_CONTROL) != 0;
        if (ctrl) layout.position.z += dy * .004f;
        const auto rotation = ctrl ? XMQuaternionRotationRollPitchYaw(0, 0, -dx * .005f)
            : XMQuaternionRotationRollPitchYaw(dy * .005f, dx * .005f, 0);
        XMStoreFloat4(&layout.orientation, XMQuaternionMultiply(rotation, XMLoadFloat4(&layout.orientation)));
    } else {
        layout.position.x += dx * .002f;
        layout.position.y -= dy * .002f;
    }
    return boundedPanelLayout(layout);
}

struct MousePointer {
    XMFLOAT2 uv{.5f, .5f};
    bool active = false, down = false;
};

struct PanelRay {
    XMFLOAT3 origin, direction;
    XMFLOAT4 orientation{0, 0, 0, 1};

    PanelRay localTo(const PanelLayout& layout) const {
        const auto inverse = XMQuaternionConjugate(XMLoadFloat4(&layout.orientation));
        PanelRay result;
        XMStoreFloat3(&result.origin, XMVector3Rotate(
            XMVectorSubtract(XMLoadFloat3(&origin), XMLoadFloat3(&layout.position)), inverse));
        XMStoreFloat3(&result.direction, XMVector3Rotate(XMLoadFloat3(&direction), inverse));
        XMStoreFloat4(&result.orientation, XMQuaternionMultiply(XMLoadFloat4(&orientation), inverse));
        return result;
    }

    std::optional<float> planeDistance() const {
        if (direction.z >= -.0001f || origin.z <= 0) return std::nullopt;
        return -origin.z / direction.z;
    }

    XMVECTOR at(float distance) const {
        return XMVectorMultiplyAdd(XMLoadFloat3(&direction), XMVectorReplicate(distance), XMLoadFloat3(&origin));
    }
};

struct PanelDrag {
    PanelControl control;
    PanelLayout initial;
    float distance;
    XMFLOAT3 start;
    XMFLOAT4 handInPanel;

    static std::optional<PanelDrag> begin(PanelControl control, PanelLayout layout, const PanelRay& ray) {
        const auto local = ray.localTo(layout);
        const auto distance = local.planeDistance();
        if (!distance) return std::nullopt;
        XMFLOAT3 start;
        XMStoreFloat3(&start, local.at(*distance));
        return PanelDrag{control, layout, *distance, start, local.orientation};
    }

    std::optional<PanelLayout> update(const PanelRay& ray, float depthStep = 0) {
        auto layout = initial;
        if (control == PanelControl::Move) {
            // Keep the grabbed point on the ray and preserve the initial wrist-to-panel rotation.
            const auto q = XMQuaternionNormalize(XMQuaternionMultiply(
                XMQuaternionConjugate(XMLoadFloat4(&handInPanel)), XMLoadFloat4(&ray.orientation)));
            XMStoreFloat4(&layout.orientation, q);
            const float next = std::clamp(distance + depthStep, .1f, 7.f);
            XMStoreFloat3(&layout.position, XMVectorSubtract(ray.at(next), XMVector3Rotate(XMLoadFloat3(&start), q)));
            const float dz = (next - distance) * ray.direction.z;
            if ((layout.position.z >= -4.5f || dz > 0) && (layout.position.z <= -.65f || dz < 0))
                distance = next;
        } else {
            const auto local = ray.localTo(initial);
            const auto toPlane = local.planeDistance();
            if (!toPlane) return std::nullopt;
            const auto drag = XMVectorSubtract(local.at(*toPlane), XMLoadFloat3(&start));
            const auto diagonal = XMVectorSet(panelWidth, panelHeight, 0, 0);
            const float delta = XMVectorGetX(XMVector3Dot(drag, diagonal)) /
                (panelWidth * panelWidth + panelHeight * panelHeight);
            resizePanel(layout, delta);
        }
        return boundedPanelLayout(layout);
    }
};

inline RECT panelControlRect(PanelControl control) {
    switch (control) {
    case PanelControl::Move: return {590, 14, 700, 47};
    case PanelControl::Reset: return {710, 14, 882, 47};
    case PanelControl::Resize: return {892, 14, width - margin, 47};
    default: return {};
    }
}

inline RECT quitButtonRect(Surface surface) {
    const int right = surface == Surface::Timeline ? width - timelineTrackStart : width - margin;
    return surface == Surface::Timeline ? RECT{right - 110, muteTop, right, muteBottom}
        : RECT{right - 130, 546, right, 584};
}

inline RECT videoFavoriteRect() { return {408, 9, 664, 48}; }

inline float surfaceWidth(Surface surface) { return surface == Surface::Timeline ? timelineWidth : panelWidth; }
inline int surfacePixels(Surface surface) { return surface == Surface::Timeline ? timelineHeight : height; }
inline float surfaceHeight(Surface surface) { return surfaceWidth(surface) * surfacePixels(surface) / width; }

inline bool hitsTimeline(float u, float v) {
    const float y = v * timelineHeight;
    return u * width >= margin && u * width < width - margin && y >= 48 && y < 124;
}

inline bool hitsVolume(float u, float v) {
    const float x = u * width, y = v * timelineHeight;
    return x >= volumeTrackStart - 18 && x <= volumeTrackEnd + 18 && y >= muteTop && y < muteBottom;
}

inline bool hitsMute(float u, float v) {
    const float x = u * width, y = v * timelineHeight;
    return x >= muteLeft && x < muteRight && y >= muteTop && y < muteBottom;
}

inline int volumePosition(float u) {
    const float fraction = (u * width - volumeTrackStart) / (volumeTrackEnd - volumeTrackStart);
    return static_cast<int>(std::clamp(fraction, 0.f, 1.f) * 100.f + .5f);
}

enum class Trigger { Idle, Pressed, Held, Released, Cancelled };

struct Pointer {
    std::optional<XMFLOAT2> uv;
    bool confirm = false;
    Trigger trigger = Trigger::Idle;
    std::optional<PanelRay> panelRay;
    float depthStep = 0;
};

inline double timelinePosition(float u) {
    return std::clamp((u * width - timelineTrackStart) / (width - 2. * timelineTrackStart), 0., 1.);
}

class ConfirmPress {
public:
    bool update(bool button, bool trigger) {
        const bool down = button || trigger;
        const bool pressed = down && !held_;
        held_ = down;
        return pressed;
    }

    void requireRelease() { held_ = true; }

private:
    bool held_ = false;
};

class FileGesture {
public:
    int update(int chordDirection, bool horizontalHeld) {
        if (!horizontalHeld) consumed_ = false;
        if (!chordDirection || consumed_) return 0;
        consumed_ = true;
        return chordDirection;
    }

    bool consumesSeek() const { return consumed_; }

private:
    bool consumed_ = false;
};

inline int firstRow(int count, int selected) {
    return std::clamp(selected - rows / 2, 0, std::max(0, count - rows));
}

constexpr int gridColumns = 3;
constexpr int gridRows = 2;
constexpr int gridTop = 213;
constexpr int gridStepX = (width - margin - filesLeft) / gridColumns;
constexpr int gridStepY = 159;
constexpr int gridGap = 8;

inline RECT shortcutRect(int index) {
    const int left = filesLeft + index % gridColumns * gridStepX;
    const int top = firstY + index / gridColumns * rowStep;
    return {left, top, left + gridStepX - gridGap, top + rowHeight};
}

inline RECT cardRect(int slot) {
    const int left = filesLeft + slot % gridColumns * gridStepX;
    const int top = gridTop + slot / gridColumns * gridStepY;
    return {left, top, left + gridStepX - gridGap, top + gridStepY - gridGap};
}

inline RECT viewButtonRect(bool grid) {
    const int right = width - margin - (grid ? 0 : 98);
    return {right - 92, 62, right, 95};
}

inline bool hitRect(float u, float v, RECT rect, Surface surface = Surface::Full) {
    const float x = u * width, y = v * surfacePixels(surface);
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

inline PanelControl panelControlAt(const std::optional<XMFLOAT2>& uv) {
    if (uv) {
        for (const auto control : {PanelControl::Move, PanelControl::Reset, PanelControl::Resize})
            if (hitRect(uv->x, uv->y, panelControlRect(control))) return control;
    }
    return PanelControl::None;
}

inline int firstCard(int count, int selected) {
    const int lastRow = (std::max(0, count - 1)) / gridColumns;
    const int selectedRow = std::max(0, selected) / gridColumns;
    return std::clamp(selectedRow - 1, 0, std::max(0, lastRow - gridRows + 1)) * gridColumns;
}

inline int hitRow(float u, float v, int count, int selected, int left = margin, int right = width - margin) {
    const float y = v * height - firstY;
    if (u * width < left || u * width >= right || y < 0 || y >= rows * rowStep)
        return -1;
    const int row = static_cast<int>(y) / rowStep;
    const int index = firstRow(count, selected) + row;
    return index < count && y - row * rowStep < rowHeight ? index : -1;
}

inline std::optional<XMFLOAT2> aim(FXMVECTOR origin, FXMVECTOR direction, bool insidePanel = true,
                                  Surface surface = Surface::Full, float scale = 1.f) {
    const float z = XMVectorGetZ(direction);
    if (XMVectorGetZ(origin) <= 0.f || z >= -.0001f) return std::nullopt;
    const auto hit = XMVectorMultiplyAdd(direction, XMVectorReplicate(-XMVectorGetZ(origin) / z), origin);
    const XMFLOAT2 uv{.5f + XMVectorGetX(hit) / (surfaceWidth(surface) * scale),
        .5f - XMVectorGetY(hit) / (surfaceHeight(surface) * scale)};
    if (insidePanel && (uv.x < 0 || uv.x >= 1 || uv.y < 0 || uv.y >= 1)) return std::nullopt;
    return uv;
}
}
