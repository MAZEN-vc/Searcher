#include "app/alignment_guides.hpp"
#include "test_runner.hpp"

#include <algorithm>
#include <vector>

using namespace searcher;

namespace {

constexpr SnapRect kWorkArea{0, 0, 1920, 1040};
constexpr SnapOptions kDefaultOpts{7, 24, true};

SnapRect makeWidgetAt(int left, int top, int width = 360, int height = 480) {
    return SnapRect{left, top, left + width, top + height};
}

}  // namespace

TEST_CASE("Tight threshold boundaries snap at <=7px and ignore >=8px") {
    // Work area center X is 960; widget width 360 -> left=780 puts centerX at 960.
    // Put Y away from center/margins/edges (top=100..580).
    {
        const SnapResult exact = computeWidgetSnap(makeWidgetAt(780, 100), kWorkArea, {}, kDefaultOpts);
        EXPECT_TRUE(exact.snappedX);
        EXPECT_FALSE(exact.snappedY);
        EXPECT_EQ(exact.snappedRect.left, 780);
        EXPECT_EQ(exact.snappedRect.right, 1140);
        ASSERT_EQ(exact.guides.size(), 1u);
        EXPECT_EQ(exact.guides[0].kind, GuideKind::ScreenCenter);
        EXPECT_EQ(exact.guides[0].orientation, GuideOrientation::Vertical);
        EXPECT_EQ(exact.guides[0].position, 960);
    }

    {
        const SnapResult pos7 = computeWidgetSnap(makeWidgetAt(787, 100), kWorkArea, {}, kDefaultOpts);
        EXPECT_TRUE(pos7.snappedX);
        EXPECT_EQ(pos7.snappedRect.left, 780);
        EXPECT_EQ(pos7.snappedRect.right, 1140);
        EXPECT_EQ(pos7.guides.size(), 1u);
    }

    {
        const SnapResult neg7 = computeWidgetSnap(makeWidgetAt(773, 100), kWorkArea, {}, kDefaultOpts);
        EXPECT_TRUE(neg7.snappedX);
        EXPECT_EQ(neg7.snappedRect.left, 780);
        EXPECT_EQ(neg7.snappedRect.right, 1140);
        EXPECT_EQ(neg7.guides.size(), 1u);
    }

    {
        const SnapResult pos8 = computeWidgetSnap(makeWidgetAt(788, 100), kWorkArea, {}, kDefaultOpts);
        EXPECT_FALSE(pos8.snappedX);
        EXPECT_FALSE(pos8.snappedY);
        EXPECT_EQ(pos8.snappedRect.left, 788);
        EXPECT_TRUE(pos8.guides.empty());
    }

    {
        const SnapResult neg8 = computeWidgetSnap(makeWidgetAt(772, 100), kWorkArea, {}, kDefaultOpts);
        EXPECT_FALSE(neg8.snappedX);
        EXPECT_FALSE(neg8.snappedY);
        EXPECT_EQ(neg8.snappedRect.left, 772);
        EXPECT_TRUE(neg8.guides.empty());
    }
}

TEST_CASE("Simultaneous horizontal and vertical screen center snapping with even and odd dimensions") {
    // Work area center: (960, 520)
    // Odd-sized widget 361x481 -> centerX = left + 180, centerY = top + 240.
    // Exact centered rect has left = 780, top = 280.
    const SnapRect candidate = makeWidgetAt(785, 274, 361, 481);
    const SnapResult res = computeWidgetSnap(candidate, kWorkArea, {}, kDefaultOpts);

    EXPECT_TRUE(res.snappedX);
    EXPECT_TRUE(res.snappedY);
    EXPECT_EQ(res.snappedRect.left, 780);
    EXPECT_EQ(res.snappedRect.top, 280);
    EXPECT_EQ(res.snappedRect.width(), 361);
    EXPECT_EQ(res.snappedRect.height(), 481);

    ASSERT_EQ(res.guides.size(), 2u);
    EXPECT_EQ(res.guides[0].orientation, GuideOrientation::Vertical);
    EXPECT_EQ(res.guides[0].kind, GuideKind::ScreenCenter);
    EXPECT_EQ(res.guides[0].position, 960);
    EXPECT_EQ(res.guides[0].spanStart, 0);
    EXPECT_EQ(res.guides[0].spanEnd, 1040);

    EXPECT_EQ(res.guides[1].orientation, GuideOrientation::Horizontal);
    EXPECT_EQ(res.guides[1].kind, GuideKind::ScreenCenter);
    EXPECT_EQ(res.guides[1].position, 520);
    EXPECT_EQ(res.guides[1].spanStart, 0);
    EXPECT_EQ(res.guides[1].spanEnd, 1920);
}

TEST_CASE("Container safe margin snapping respects edge polarity") {
    // Left safe margin = 24
    const SnapResult leftMargin = computeWidgetSnap(makeWidgetAt(20, 200), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(leftMargin.snappedX);
    EXPECT_EQ(leftMargin.snappedRect.left, 24);
    ASSERT_EQ(leftMargin.guides.size(), 1u);
    EXPECT_EQ(leftMargin.guides[0].kind, GuideKind::SafeMargin);
    EXPECT_EQ(leftMargin.guides[0].position, 24);

    // Right safe margin = 1920 - 24 = 1896 -> left = 1896 - 360 = 1536
    const SnapResult rightMargin = computeWidgetSnap(makeWidgetAt(1531, 200), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(rightMargin.snappedX);
    EXPECT_EQ(rightMargin.snappedRect.right, 1896);
    ASSERT_EQ(rightMargin.guides.size(), 1u);
    EXPECT_EQ(rightMargin.guides[0].kind, GuideKind::SafeMargin);
    EXPECT_EQ(rightMargin.guides[0].position, 1896);

    // Top safe margin = 24
    const SnapResult topMargin = computeWidgetSnap(makeWidgetAt(300, 28), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(topMargin.snappedY);
    EXPECT_EQ(topMargin.snappedRect.top, 24);
    ASSERT_EQ(topMargin.guides.size(), 1u);
    EXPECT_EQ(topMargin.guides[0].kind, GuideKind::SafeMargin);
    EXPECT_EQ(topMargin.guides[0].orientation, GuideOrientation::Horizontal);
    EXPECT_EQ(topMargin.guides[0].position, 24);

    // Bottom safe margin = 1040 - 24 = 1016 -> top = 1016 - 480 = 536
    const SnapResult bottomMargin = computeWidgetSnap(makeWidgetAt(300, 540), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(bottomMargin.snappedY);
    EXPECT_EQ(bottomMargin.snappedRect.bottom, 1016);
    ASSERT_EQ(bottomMargin.guides.size(), 1u);
    EXPECT_EQ(bottomMargin.guides[0].kind, GuideKind::SafeMargin);
    EXPECT_EQ(bottomMargin.guides[0].position, 1016);

    // Widget right edge near left safe margin (left=-335, right=25) must NOT snap right edge to 24
    const SnapResult wrongPolarity = computeWidgetSnap(makeWidgetAt(-335, 200), kWorkArea, {}, kDefaultOpts);
    EXPECT_FALSE(wrongPolarity.snappedX);
    EXPECT_EQ(wrongPolarity.snappedRect.left, -335);
    EXPECT_TRUE(wrongPolarity.guides.empty());
}

TEST_CASE("Screen outer edge snapping") {
    const SnapResult leftEdge = computeWidgetSnap(makeWidgetAt(5, 200), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(leftEdge.snappedX);
    EXPECT_EQ(leftEdge.snappedRect.left, 0);
    ASSERT_EQ(leftEdge.guides.size(), 1u);
    EXPECT_EQ(leftEdge.guides[0].kind, GuideKind::ScreenEdge);
    EXPECT_EQ(leftEdge.guides[0].position, 0);

    const SnapResult rightEdge = computeWidgetSnap(makeWidgetAt(1555, 200), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(rightEdge.snappedX);
    EXPECT_EQ(rightEdge.snappedRect.right, 1920);
    ASSERT_EQ(rightEdge.guides.size(), 1u);
    EXPECT_EQ(rightEdge.guides[0].kind, GuideKind::ScreenEdge);
    EXPECT_EQ(rightEdge.guides[0].position, 1920);

    const SnapResult topEdge = computeWidgetSnap(makeWidgetAt(300, -6), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(topEdge.snappedY);
    EXPECT_EQ(topEdge.snappedRect.top, 0);
    ASSERT_EQ(topEdge.guides.size(), 1u);
    EXPECT_EQ(topEdge.guides[0].kind, GuideKind::ScreenEdge);
    EXPECT_EQ(topEdge.guides[0].position, 0);

    const SnapResult bottomEdge = computeWidgetSnap(makeWidgetAt(300, 565), kWorkArea, {}, kDefaultOpts);
    EXPECT_TRUE(bottomEdge.snappedY);
    EXPECT_EQ(bottomEdge.snappedRect.bottom, 1040);
    ASSERT_EQ(bottomEdge.guides.size(), 1u);
    EXPECT_EQ(bottomEdge.guides[0].kind, GuideKind::ScreenEdge);
    EXPECT_EQ(bottomEdge.guides[0].position, 1040);
}

TEST_CASE("Peer widget alignment for all edges, centers, span bounds, and monitor filtering") {
    // Peer sits at [400, 120, 700, 520] (width=300, height=400, centerX=550, centerY=320)
    const SnapRect peer{400, 120, 700, 520};
    // Off-monitor peer that must be ignored even though its X matches candidate
    const SnapRect offMonitorPeer{1920, 100, 2320, 500};
    const std::vector<SnapRect> peers{peer, offMonitorPeer};

    // X: left-to-left (400)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(404, 600, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.left, 400);
        ASSERT_EQ(r.guides.size(), 1u);
        EXPECT_EQ(r.guides[0].kind, GuideKind::PeerWidget);
        EXPECT_EQ(r.guides[0].position, 400);
        EXPECT_EQ(r.guides[0].spanStart, 120);
        EXPECT_EQ(r.guides[0].spanEnd, 800);
    }
    // X: right-to-right (700 -> left=500 for width=200)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(496, 600, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.right, 700);
        EXPECT_EQ(r.guides[0].position, 700);
    }
    // X: left-to-right (700)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(705, 600, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.left, 700);
        EXPECT_EQ(r.guides[0].position, 700);
    }
    // X: right-to-left (400 -> left=200 for width=200)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(195, 600, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.right, 400);
        EXPECT_EQ(r.guides[0].position, 400);
    }
    // X: centerX-to-centerX (550 -> left=450 for width=200)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(455, 600, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.centerX(), 550);
        EXPECT_EQ(r.guides[0].position, 550);
    }

    // Y: top-to-top (120)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(1200, 125, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedY);
        EXPECT_EQ(r.snappedRect.top, 120);
        ASSERT_EQ(r.guides.size(), 1u);
        EXPECT_EQ(r.guides[0].orientation, GuideOrientation::Horizontal);
        EXPECT_EQ(r.guides[0].kind, GuideKind::PeerWidget);
        EXPECT_EQ(r.guides[0].position, 120);
        EXPECT_EQ(r.guides[0].spanStart, 400);
        EXPECT_EQ(r.guides[0].spanEnd, 1400);
    }
    // Y: bottom-to-bottom (520 -> top=320 for height=200)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(1200, 315, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedY);
        EXPECT_EQ(r.snappedRect.bottom, 520);
        EXPECT_EQ(r.guides[0].position, 520);
    }
    // Y: top-to-bottom (520)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(1200, 524, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedY);
        EXPECT_EQ(r.snappedRect.top, 520);
        EXPECT_EQ(r.guides[0].position, 520);
    }
    // Y: bottom-to-top (120 -> top=-80 for height=200, span clamped to workArea.left..right)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(1200, -76, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedY);
        EXPECT_EQ(r.snappedRect.bottom, 120);
        EXPECT_EQ(r.guides[0].position, 120);
    }
    // Y: centerY-to-centerY (320 -> top=220 for height=200)
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(1200, 214, 200, 200), kWorkArea, peers, kDefaultOpts);
        EXPECT_TRUE(r.snappedY);
        EXPECT_EQ(r.snappedRect.centerY(), 320);
        EXPECT_EQ(r.guides[0].position, 320);
    }

    // Off-monitor peer at X=1920 must NOT attract candidate right edge at 1915 when checking against custom workArea
    // Note: ScreenEdge right=1920 is at delta +5, whereas if offMonitorPeer was at X=1700 on another monitor (above workArea):
    const SnapRect aboveMonitorPeer{1200, -500, 1400, -100};
    const SnapResult ignored = computeWidgetSnap(makeWidgetAt(1203, 200, 200, 200), kWorkArea, {aboveMonitorPeer}, kDefaultOpts);
    EXPECT_FALSE(ignored.snappedX);
    EXPECT_TRUE(ignored.guides.empty());
}

TEST_CASE("Closest delta wins and tie-breaking follows priority order") {
    // Peer at X=963 (width=100 -> left=963). Work center X=960.
    // Candidate width=200 -> centerX = left + 100.
    // At left=863 (centerX=963): delta to peer left (963) is 0 (if candidate.left=963? no, put peer at center=963 via left=913, right=1013).
    const SnapRect peerCentered963{913, 80, 1013, 200}; // centerX = 963
    // Candidate centerX = 962 -> |960 - 962| = 2 (ScreenCenter) vs |963 - 962| = 1 (PeerWidget).
    // Smaller delta (PeerWidget, 1px) MUST beat ScreenCenter (2px).
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(862, 600, 200, 200), kWorkArea, {peerCentered963}, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.centerX(), 963);
        ASSERT_EQ(r.guides.size(), 1u);
        EXPECT_EQ(r.guides[0].kind, GuideKind::PeerWidget);
    }

    // Equal delta tie-break: ScreenCenter (delta -2) vs PeerWidget (delta +2)
    // Peer centerX = 964 -> candidate centerX = 962: ScreenCenter delta=-2, PeerWidget delta=+2
    const SnapRect peerCentered964{914, 80, 1014, 200};
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(862, 600, 200, 200), kWorkArea, {peerCentered964}, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.centerX(), 960);
        ASSERT_EQ(r.guides.size(), 1u);
        EXPECT_EQ(r.guides[0].kind, GuideKind::ScreenCenter);
    }

    // Equal delta tie-break: PeerWidget vs SafeMargin
    // Safe left = 24. Put peer left = 30 (different width so only left edge aligns).
    // Candidate left = 27 -> SafeMargin delta=-3, PeerWidget delta=+3.
    const SnapRect peerAt30{30, 600, 280, 800};
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(27, 150, 200, 200), kWorkArea, {peerAt30}, kDefaultOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.left, 30);
        ASSERT_EQ(r.guides.size(), 1u);
        EXPECT_EQ(r.guides[0].kind, GuideKind::PeerWidget);
        EXPECT_EQ(r.guides[0].position, 30);
    }

    // Equal delta tie-break: SafeMargin vs ScreenEdge (if threshold >= 12)
    const SnapOptions wideOpts{12, 24, true};
    // Candidate left = 12 -> ScreenEdge delta=-12, SafeMargin delta=+12 -> SafeMargin wins.
    {
        const SnapResult r = computeWidgetSnap(makeWidgetAt(12, 200, 200, 200), kWorkArea, {}, wideOpts);
        EXPECT_TRUE(r.snappedX);
        EXPECT_EQ(r.snappedRect.left, 24);
        ASSERT_EQ(r.guides.size(), 1u);
        EXPECT_EQ(r.guides[0].kind, GuideKind::SafeMargin);
    }
}

TEST_CASE("Coincident guides deduplicate and merge spans cleanly") {
    // Peer left sits directly on SafeMargin X=24
    const SnapRect peerOnSafeMargin{24, 600, 260, 800};
    const SnapResult r1 = computeWidgetSnap(makeWidgetAt(22, 120, 200, 200), kWorkArea, {peerOnSafeMargin}, kDefaultOpts);
    EXPECT_TRUE(r1.snappedX);
    EXPECT_EQ(r1.snappedRect.left, 24);
    ASSERT_EQ(r1.guides.size(), 1u);
    EXPECT_EQ(r1.guides[0].orientation, GuideOrientation::Vertical);
    EXPECT_EQ(r1.guides[0].position, 24);
    EXPECT_EQ(r1.guides[0].kind, GuideKind::PeerWidget);
    EXPECT_EQ(r1.guides[0].spanStart, 0);
    EXPECT_EQ(r1.guides[0].spanEnd, 1040);

    // Two peers sharing left=400 at different Y ranges -> single guide with merged Y span
    const std::vector<SnapRect> stackedPeers{
        SnapRect{400, 80, 620, 220},
        SnapRect{400, 680, 620, 860},
    };
    const SnapResult r2 = computeWidgetSnap(makeWidgetAt(403, 350, 200, 180), kWorkArea, stackedPeers, kDefaultOpts);
    EXPECT_TRUE(r2.snappedX);
    EXPECT_EQ(r2.snappedRect.left, 400);
    ASSERT_EQ(r2.guides.size(), 1u);
    EXPECT_EQ(r2.guides[0].position, 400);
    EXPECT_EQ(r2.guides[0].spanStart, 80);
    EXPECT_EQ(r2.guides[0].spanEnd, 860);
}

TEST_CASE("snapEnabled false disables snapping and clears guides") {
    const SnapOptions disabledOpts{7, 24, false};
    const SnapRect peer{780, 280, 1140, 760};
    const SnapRect candidate = makeWidgetAt(780, 280);
    const SnapResult r = computeWidgetSnap(candidate, kWorkArea, {peer}, disabledOpts);

    EXPECT_FALSE(r.snappedX);
    EXPECT_FALSE(r.snappedY);
    EXPECT_EQ(r.snappedRect, candidate);
    EXPECT_TRUE(r.guides.empty());
}

TEST_CASE("Multi-monitor negative virtual screen coordinates work identically") {
    const SnapRect leftMonitor{-1920, 0, 0, 1040};
    // Center is (-960, 520). Safe margins at -1896, -24, 24, 1016.
    const SnapResult centerSnap = computeWidgetSnap(makeWidgetAt(-1142, 278, 360, 480), leftMonitor, {}, kDefaultOpts);
    EXPECT_TRUE(centerSnap.snappedX);
    EXPECT_TRUE(centerSnap.snappedY);
    EXPECT_EQ(centerSnap.snappedRect.left, -1140);
    EXPECT_EQ(centerSnap.snappedRect.top, 280);
    ASSERT_EQ(centerSnap.guides.size(), 2u);
    EXPECT_EQ(centerSnap.guides[0].position, -960);
    EXPECT_EQ(centerSnap.guides[0].spanStart, 0);
    EXPECT_EQ(centerSnap.guides[0].spanEnd, 1040);
    EXPECT_EQ(centerSnap.guides[1].position, 520);
    EXPECT_EQ(centerSnap.guides[1].spanStart, -1920);
    EXPECT_EQ(centerSnap.guides[1].spanEnd, 0);

    const SnapResult safeSnap = computeWidgetSnap(makeWidgetAt(-1892, 200, 360, 480), leftMonitor, {}, kDefaultOpts);
    EXPECT_TRUE(safeSnap.snappedX);
    EXPECT_EQ(safeSnap.snappedRect.left, -1896);
    ASSERT_EQ(safeSnap.guides.size(), 1u);
    EXPECT_EQ(safeSnap.guides[0].kind, GuideKind::SafeMargin);
    EXPECT_EQ(safeSnap.guides[0].position, -1896);
}

TEST_CASE("Guide styling resolves theme neutral blending, opacity 35%-55%, and line style") {
    const GuideLineStyle darkCenter = resolveAlignmentGuideStyle("#0078D4", true, GuideKind::ScreenCenter);
    const GuideLineStyle darkPeer = resolveAlignmentGuideStyle("#0078D4", true, GuideKind::PeerWidget);
    const GuideLineStyle darkMargin = resolveAlignmentGuideStyle("#0078D4", true, GuideKind::SafeMargin);
    const GuideLineStyle darkEdge = resolveAlignmentGuideStyle("#0078D4", true, GuideKind::ScreenEdge);

    EXPECT_EQ(darkCenter, darkPeer);
    EXPECT_EQ(darkMargin, darkEdge);
    EXPECT_FALSE(darkCenter.dashed);
    EXPECT_TRUE(darkMargin.dashed);

    // 50% #0078D4 (0,120,212) + 50% #bcc3cf (188,195,207) = (94, 158, 210)
    EXPECT_EQ(darkCenter.r, 94);
    EXPECT_EQ(darkCenter.g, 158);
    EXPECT_EQ(darkCenter.b, 210);
    EXPECT_GE(darkCenter.a, 89);
    EXPECT_LE(darkCenter.a, 140);
    EXPECT_GE(darkMargin.a, 89);
    EXPECT_LE(darkMargin.a, 140);

    const GuideLineStyle lightCenter = resolveAlignmentGuideStyle("#0078D4", false, GuideKind::ScreenCenter);
    const GuideLineStyle lightMargin = resolveAlignmentGuideStyle("#0078D4", false, GuideKind::SafeMargin);
    EXPECT_FALSE(lightCenter.dashed);
    EXPECT_TRUE(lightMargin.dashed);
    // 50% (0,120,212) + 50% (73,80,94) = (37, 100, 153)
    EXPECT_EQ(lightCenter.r, 37);
    EXPECT_EQ(lightCenter.g, 100);
    EXPECT_EQ(lightCenter.b, 153);
    EXPECT_GE(lightCenter.a, 89);
    EXPECT_LE(lightCenter.a, 140);
    EXPECT_GE(lightMargin.a, 89);
    EXPECT_LE(lightMargin.a, 140);

    // Without leading '#' and custom accent
    const GuideLineStyle custom = resolveAlignmentGuideStyle("00b294", true, GuideKind::ScreenCenter);
    EXPECT_EQ(custom.r, 94);
    EXPECT_EQ(custom.g, 187);
    EXPECT_EQ(custom.b, 178);

    // Malformed hex falls back cleanly to default #0078D4
    EXPECT_EQ(resolveAlignmentGuideStyle("", true, GuideKind::ScreenCenter), darkCenter);
    EXPECT_EQ(resolveAlignmentGuideStyle("#12", true, GuideKind::ScreenCenter), darkCenter);
    EXPECT_EQ(resolveAlignmentGuideStyle("zzzzzz", true, GuideKind::ScreenCenter), darkCenter);
}

TEST_MAIN()
