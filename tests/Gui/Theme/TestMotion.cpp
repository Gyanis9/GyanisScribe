#include "Gui/Theme/Motion.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>

using GyanisScribe::Gui::cubicBezier;
using GyanisScribe::Gui::kPopSpring;
using GyanisScribe::Gui::kSnapSpring;
using GyanisScribe::Gui::springProgress;
using GyanisScribe::Gui::springSettleMs;
using GyanisScribe::Gui::SpringValue;

TEST(Motion, OverDampedSnapNeverOvershoots)
{
    qreal peak = 0.0;
    for (int ms = 0; ms <= 1000; ++ms)
    {
        peak = std::max(peak, springProgress(kSnapSpring, ms / 1000.0));
    }
    EXPECT_LE(peak, 1.0001);
    EXPECT_GE(springSettleMs(kSnapSpring), 200);
    EXPECT_LE(springSettleMs(kSnapSpring), 320);
}

TEST(Motion, UnderDampedPopOvershootsThenSettles)
{
    qreal peak = 0.0;
    for (int ms = 0; ms <= 1000; ++ms)
    {
        peak = std::max(peak, springProgress(kPopSpring, ms / 1000.0));
    }
    EXPECT_GT(peak, 1.10);
    EXPECT_LT(peak, 1.25);
    EXPECT_GE(springSettleMs(kPopSpring), 400);
    EXPECT_LE(springSettleMs(kPopSpring), 520);
}

TEST(Motion, CubicBezierHitsItsEndpointsAndStaysMonotonic)
{
    qreal previous = -1.0;
    for (int step = 0; step <= 100; ++step)
    {
        const qreal t = step / 100.0;
        const qreal y = cubicBezier(0.215, 0.61, 0.355, 1.0, t);
        EXPECT_GE(y, previous);
        previous = y;
    }
    EXPECT_NEAR(cubicBezier(0.215, 0.61, 0.355, 1.0, 0.0), 0.0, 1e-6);
    EXPECT_NEAR(cubicBezier(0.215, 0.61, 0.355, 1.0, 1.0), 1.0, 1e-6);
}

TEST(Motion, SpringValueCanBeSteppedWithoutARealClock)
{
    SpringValue spring;
    spring.setSpec(kPopSpring);
    spring.setImmediate(0.0);
    spring.animateTo(1.0);
    spring.advanceBy(springSettleMs(kPopSpring));
    EXPECT_DOUBLE_EQ(spring.value(), 1.0);
    EXPECT_FALSE(spring.isRunning());
}

TEST(Motion, DisabledAnimationsJumpStraightToTheTarget)
{
    SpringValue spring;
    spring.setAnimationsEnabled(false);
    spring.setImmediate(0.2);
    spring.animateTo(1.0);
    EXPECT_DOUBLE_EQ(spring.value(), 1.0);
    EXPECT_FALSE(spring.isRunning());
}

TEST(Motion, DisablingAnimationsMidFlightEndsTheAnimation)
{
    SpringValue spring;
    spring.setSpec(kPopSpring);
    spring.setImmediate(0.0);
    spring.animateTo(1.0);
    ASSERT_TRUE(spring.isRunning());

    spring.setAnimationsEnabled(false);

    EXPECT_DOUBLE_EQ(spring.value(), 1.0);
    EXPECT_FALSE(spring.isRunning());
}

TEST(Motion, SpringSettleMsMatchesTheFullLinearScan)
{
    using GyanisScribe::Gui::SpringSpec;
    // 三种阻尼分支、质量变化、极大阻尼与退化规格都走一遍：优化前的判据是逐毫秒扫 0..2000，
    // 取最后一次越界的毫秒再加一帧，并夹 80ms 下限。
    const std::array<SpringSpec, 19> specs{{
        kSnapSpring,
        kPopSpring,
        SpringSpec{400.0, 40.0, 1.0},
        SpringSpec{1200.0, 30.0, 1.0},
        SpringSpec{200.0, 2.0, 1.0},
        SpringSpec{200.0, 90.0, 1.0},
        SpringSpec{100.0, 2000.0, 1.0},
        SpringSpec{1200.0, 80.0, 2.0},
        SpringSpec{1200.0, 80.0, 0.0},
        SpringSpec{0.0, 10.0, 1.0},
        SpringSpec{-5.0, 10.0, 1.0},
        SpringSpec{100.0, 0.0, 1.0},
        SpringSpec{100.0, -1.0, 1.0},
        SpringSpec{1600.0, 20.0, 1.0},
        SpringSpec{500.0, 5.0, 1.0},
        SpringSpec{50.0, 1000.0, 1.0},
        SpringSpec{10000.0, 10.0, 1.0},
        SpringSpec{300.0, 300.0, 1.2},
        SpringSpec{300.0, 49.0, 1.0},
    }};
    const std::array<qreal, 10> bands{0.01, 0.001, 0.05, 0.1, 1.0, 2.0, -1.0, 0.0, 0.0001, 0.02};
    for (const auto &spec: specs)
    {
        for (const qreal band: bands)
        {
            int lastOutside = 0;
            for (int ms = 0; ms <= 2000; ++ms)
            {
                if (std::abs(1.0 - springProgress(spec, ms / 1000.0)) >= band)
                {
                    lastOutside = ms;
                }
            }
            const int expected = std::max(80, lastOutside + 16);
            EXPECT_EQ(springSettleMs(spec, band), expected) << "stiffness=" << spec.stiffness << " damping=" << spec.damping << " mass=" << spec.mass << " band=" << band;
        }
    }
}
