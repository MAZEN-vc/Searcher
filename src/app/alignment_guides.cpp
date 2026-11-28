#include "app/alignment_guides.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace searcher {
namespace {

constexpr int kMaxActiveGuides = 4;

struct AxisCandidate {
    int delta = 0;
    int guidePos = 0;
    GuideKind kind = GuideKind::ScreenCenter;
    bool isPeer = false;
    int peerStart = 0;
    int peerEnd = 0;
};

int guidePriority(GuideKind kind) {
    switch (kind) {
        case GuideKind::ScreenCenter: return 0;
        case GuideKind::PeerWidget:   return 1;
        case GuideKind::SafeMargin:   return 2;
        case GuideKind::ScreenEdge:   return 3;
    }
    return 4;
}

bool rectsIntersect(const SnapRect& a, const SnapRect& b) {
    return a.right > b.left && a.left < b.right &&
           a.bottom > b.top && a.top < b.bottom;
}

bool selectBestAxisDelta(
    const std::vector<AxisCandidate>& candidates,
    int thresholdPx,
    int& bestDeltaOut) {
    bool found = false;
    int bestAbs = std::numeric_limits<int>::max();
    int bestRank = std::numeric_limits<int>::max();
    int bestDelta = 0;

    for (const auto& c : candidates) {
        const int absDelta = std::abs(c.delta);
        if (absDelta > thresholdPx) {
            continue;
        }
        const int rank = guidePriority(c.kind);
        if (!found || absDelta < bestAbs || (absDelta == bestAbs && rank < bestRank)) {
            found = true;
            bestAbs = absDelta;
            bestRank = rank;
            bestDelta = c.delta;
        }
    }

    if (found) {
        bestDeltaOut = bestDelta;
    }
    return found;
}

void addOrMergeGuide(std::vector<AlignmentGuide>& out, const AlignmentGuide& guide) {
    if (guide.spanEnd <= guide.spanStart) {
        return;
    }
    for (auto& existing : out) {
        if (existing.orientation == guide.orientation && existing.position == guide.position) {
            existing.spanStart = std::min(existing.spanStart, guide.spanStart);
            existing.spanEnd = std::max(existing.spanEnd, guide.spanEnd);
            if (guidePriority(guide.kind) < guidePriority(existing.kind)) {
                existing.kind = guide.kind;
            }
            return;
        }
    }
    out.push_back(guide);
}

void emitAxisGuides(
    const std::vector<AxisCandidate>& candidates,
    GuideOrientation orientation,
    int winningDelta,
    int snappedOrthoStart,
    int snappedOrthoEnd,
    int workOrthoStart,
    int workOrthoEnd,
    std::vector<AlignmentGuide>& out) {
    for (const auto& c : candidates) {
        if (c.delta != winningDelta) {
            continue;
        }
        int spanStart = workOrthoStart;
        int spanEnd = workOrthoEnd;
        if (c.isPeer) {
            spanStart = std::max(workOrthoStart, std::min(snappedOrthoStart, c.peerStart));
            spanEnd = std::min(workOrthoEnd, std::max(snappedOrthoEnd, c.peerEnd));
        }
        addOrMergeGuide(out, AlignmentGuide{
            orientation,
            c.kind,
            c.guidePos,
            spanStart,
            spanEnd
        });
    }
}

int parseHexNibble(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

void parseHexRgb(std::string_view hex, uint8_t& rOut, uint8_t& gOut, uint8_t& bOut) {
    // Fallback #0078D4 matching ui/js/state.js parseHexColor
    rOut = 0;
    gOut = 120;
    bOut = 212;

    while (!hex.empty() && (hex.front() == ' ' || hex.front() == '\t')) {
        hex.remove_prefix(1);
    }
    while (!hex.empty() && (hex.back() == ' ' || hex.back() == '\t')) {
        hex.remove_suffix(1);
    }
    if (!hex.empty() && hex.front() == '#') {
        hex.remove_prefix(1);
    }
    if (hex.size() != 6) {
        return;
    }

    int nibbles[6]{};
    for (size_t i = 0; i < 6; ++i) {
        nibbles[i] = parseHexNibble(hex[i]);
        if (nibbles[i] < 0) {
            return;
        }
    }

    rOut = static_cast<uint8_t>((nibbles[0] << 4) | nibbles[1]);
    gOut = static_cast<uint8_t>((nibbles[2] << 4) | nibbles[3]);
    bOut = static_cast<uint8_t>((nibbles[4] << 4) | nibbles[5]);
}

}  // namespace

SnapResult computeWidgetSnap(
    const SnapRect& candidate,
    const SnapRect& workArea,
    const std::vector<SnapRect>& peerWidgets,
    const SnapOptions& options) {
    SnapResult result;
    result.snappedRect = candidate;

    if (!options.snapEnabled || options.thresholdPx <= 0 ||
        candidate.width() <= 0 || candidate.height() <= 0 ||
        workArea.width() <= 0 || workArea.height() <= 0) {
        return result;
    }

    std::vector<SnapRect> activePeers;
    activePeers.reserve(peerWidgets.size());
    for (const auto& p : peerWidgets) {
        if (p.width() > 0 && p.height() > 0 && rectsIntersect(p, workArea)) {
            activePeers.push_back(p);
        }
    }

    std::vector<AxisCandidate> xCandidates;
    std::vector<AxisCandidate> yCandidates;
    xCandidates.reserve(5 + activePeers.size() * 5);
    yCandidates.reserve(5 + activePeers.size() * 5);

    const int cx = candidate.centerX();
    const int cy = candidate.centerY();
    const int workCx = workArea.centerX();
    const int workCy = workArea.centerY();

    // Screen / work-area centers
    xCandidates.push_back(AxisCandidate{ workCx - cx, workCx, GuideKind::ScreenCenter, false, 0, 0 });
    yCandidates.push_back(AxisCandidate{ workCy - cy, workCy, GuideKind::ScreenCenter, false, 0, 0 });

    // Container safe margins
    if (options.safeMarginPx > 0 && workArea.width() > options.safeMarginPx * 2) {
        const int safeLeft = workArea.left + options.safeMarginPx;
        const int safeRight = workArea.right - options.safeMarginPx;
        xCandidates.push_back(AxisCandidate{ safeLeft - candidate.left, safeLeft, GuideKind::SafeMargin, false, 0, 0 });
        xCandidates.push_back(AxisCandidate{ safeRight - candidate.right, safeRight, GuideKind::SafeMargin, false, 0, 0 });
    }
    if (options.safeMarginPx > 0 && workArea.height() > options.safeMarginPx * 2) {
        const int safeTop = workArea.top + options.safeMarginPx;
        const int safeBottom = workArea.bottom - options.safeMarginPx;
        yCandidates.push_back(AxisCandidate{ safeTop - candidate.top, safeTop, GuideKind::SafeMargin, false, 0, 0 });
        yCandidates.push_back(AxisCandidate{ safeBottom - candidate.bottom, safeBottom, GuideKind::SafeMargin, false, 0, 0 });
    }

    // Screen / work-area outer edges
    xCandidates.push_back(AxisCandidate{ workArea.left - candidate.left, workArea.left, GuideKind::ScreenEdge, false, 0, 0 });
    xCandidates.push_back(AxisCandidate{ workArea.right - candidate.right, workArea.right, GuideKind::ScreenEdge, false, 0, 0 });
    yCandidates.push_back(AxisCandidate{ workArea.top - candidate.top, workArea.top, GuideKind::ScreenEdge, false, 0, 0 });
    yCandidates.push_back(AxisCandidate{ workArea.bottom - candidate.bottom, workArea.bottom, GuideKind::ScreenEdge, false, 0, 0 });

    // Peer widgets (edges and centers)
    for (const auto& p : activePeers) {
        const int pCx = p.centerX();
        const int pCy = p.centerY();

        xCandidates.push_back(AxisCandidate{ p.left - candidate.left, p.left, GuideKind::PeerWidget, true, p.top, p.bottom });
        xCandidates.push_back(AxisCandidate{ p.right - candidate.right, p.right, GuideKind::PeerWidget, true, p.top, p.bottom });
        xCandidates.push_back(AxisCandidate{ p.right - candidate.left, p.right, GuideKind::PeerWidget, true, p.top, p.bottom });
        xCandidates.push_back(AxisCandidate{ p.left - candidate.right, p.left, GuideKind::PeerWidget, true, p.top, p.bottom });
        xCandidates.push_back(AxisCandidate{ pCx - cx, pCx, GuideKind::PeerWidget, true, p.top, p.bottom });

        yCandidates.push_back(AxisCandidate{ p.top - candidate.top, p.top, GuideKind::PeerWidget, true, p.left, p.right });
        yCandidates.push_back(AxisCandidate{ p.bottom - candidate.bottom, p.bottom, GuideKind::PeerWidget, true, p.left, p.right });
        yCandidates.push_back(AxisCandidate{ p.bottom - candidate.top, p.bottom, GuideKind::PeerWidget, true, p.left, p.right });
        yCandidates.push_back(AxisCandidate{ p.top - candidate.bottom, p.top, GuideKind::PeerWidget, true, p.left, p.right });
        yCandidates.push_back(AxisCandidate{ pCy - cy, pCy, GuideKind::PeerWidget, true, p.left, p.right });
    }

    int dx = 0;
    int dy = 0;
    result.snappedX = selectBestAxisDelta(xCandidates, options.thresholdPx, dx);
    result.snappedY = selectBestAxisDelta(yCandidates, options.thresholdPx, dy);

    if (result.snappedX) {
        result.snappedRect.left = candidate.left + dx;
        result.snappedRect.right = candidate.right + dx;
    }
    if (result.snappedY) {
        result.snappedRect.top = candidate.top + dy;
        result.snappedRect.bottom = candidate.bottom + dy;
    }

    if (result.snappedX) {
        emitAxisGuides(
            xCandidates,
            GuideOrientation::Vertical,
            dx,
            result.snappedRect.top,
            result.snappedRect.bottom,
            workArea.top,
            workArea.bottom,
            result.guides);
    }
    if (result.snappedY) {
        emitAxisGuides(
            yCandidates,
            GuideOrientation::Horizontal,
            dy,
            result.snappedRect.left,
            result.snappedRect.right,
            workArea.left,
            workArea.right,
            result.guides);
    }

    std::stable_sort(result.guides.begin(), result.guides.end(), [](const AlignmentGuide& a, const AlignmentGuide& b) {
        return guidePriority(a.kind) < guidePriority(b.kind);
    });
    if (result.guides.size() > static_cast<size_t>(kMaxActiveGuides)) {
        result.guides.resize(static_cast<size_t>(kMaxActiveGuides));
    }

    return result;
}

GuideLineStyle resolveAlignmentGuideStyle(
    std::string_view accentHex,
    bool darkMode,
    GuideKind kind) {
    uint8_t ar = 0;
    uint8_t ag = 0;
    uint8_t ab = 0;
    parseHexRgb(accentHex, ar, ag, ab);

    // Blend 50% accent + 50% app theme neutral (--text-secondary from ui/styles.css)
    const uint8_t nr = darkMode ? 188 : 73;
    const uint8_t ng = darkMode ? 195 : 80;
    const uint8_t nb = darkMode ? 207 : 94;

    GuideLineStyle style;
    style.r = static_cast<uint8_t>((static_cast<int>(ar) + static_cast<int>(nr) + 1) / 2);
    style.g = static_cast<uint8_t>((static_cast<int>(ag) + static_cast<int>(ng) + 1) / 2);
    style.b = static_cast<uint8_t>((static_cast<int>(ab) + static_cast<int>(nb) + 1) / 2);

    switch (kind) {
        case GuideKind::ScreenCenter:
        case GuideKind::PeerWidget:
            style.dashed = false;
            style.a = darkMode ? 122 : 117;
            break;
        case GuideKind::SafeMargin:
        case GuideKind::ScreenEdge:
            style.dashed = true;
            style.a = darkMode ? 107 : 102;
            break;
    }

    return style;
}

}  // namespace searcher
