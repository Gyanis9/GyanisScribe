// DXGI 0 超时路径的四条边界：等待超时有/无缓存、重复接口失效、全黑回落。
// 设备调用本身造不出假重复接口，这一组只钉纯决策层；真机取帧由 TestDxgiCaptureSource 的读数与门禁用例覆盖。

#include "Plugins/CaptureSources/DxgiAcquirePolicy.h"

#ifdef Q_OS_WIN
#include <windows.h>

#include <dxgi.h>

#include <gtest/gtest.h>

#include <ios>

using GyanisScribe::Plugins::Dxgi::AcquireOutcome;
using GyanisScribe::Plugins::Dxgi::FrameDisposition;
using GyanisScribe::Plugins::Dxgi::isDeviceLost;
using GyanisScribe::Plugins::Dxgi::resolveAcquireOutcome;
using GyanisScribe::Plugins::Dxgi::resolveFrameDisposition;
using GyanisScribe::Plugins::Dxgi::shouldRebuildAfterDuplicateFailure;

/**
 * @brief 钉住等待超时但有缓存帧时交回缓存，而不是报错
 */
TEST(DxgiAcquirePolicy, WaitTimeoutWithCachedFrameReusesIt)
{
    EXPECT_EQ(resolveAcquireOutcome(DXGI_ERROR_WAIT_TIMEOUT, true), AcquireOutcome::CachedFrame);
}

/**
 * @brief 钉住等待超时且没有缓存帧时按首帧未就绪上报
 */
TEST(DxgiAcquirePolicy, WaitTimeoutWithoutCachedFrameReportsFirstFrameMissing)
{
    EXPECT_EQ(resolveAcquireOutcome(DXGI_ERROR_WAIT_TIMEOUT, false), AcquireOutcome::FirstFrameMissing);
}

/**
 * @brief 钉住重复接口失效时走重开一轮，不论有没有缓存帧
 */
TEST(DxgiAcquirePolicy, AccessLostReopensDuplication)
{
    EXPECT_EQ(resolveAcquireOutcome(DXGI_ERROR_ACCESS_LOST, true), AcquireOutcome::ReopenDuplication);
    EXPECT_EQ(resolveAcquireOutcome(DXGI_ERROR_ACCESS_LOST, false), AcquireOutcome::ReopenDuplication);
}

/**
 * @brief 钉住成功取帧走新帧这一档
 */
TEST(DxgiAcquirePolicy, SuccessYieldsNewFrame)
{
    EXPECT_EQ(resolveAcquireOutcome(S_OK, false), AcquireOutcome::NewFrame);
    EXPECT_EQ(resolveAcquireOutcome(S_OK, true), AcquireOutcome::NewFrame);
}

/**
 * @brief 钉住其余失败原样上报，不被当成超时或失效
 */
TEST(DxgiAcquirePolicy, OtherFailuresAreReported)
{
    EXPECT_EQ(resolveAcquireOutcome(E_FAIL, true), AcquireOutcome::Failed);
    EXPECT_EQ(resolveAcquireOutcome(DXGI_ERROR_INVALID_CALL, false), AcquireOutcome::Failed);
}

/**
 * @brief 钉住设备移除或重置要重建设备，而访问丢失与普通失败不能误判成设备丢失
 */
TEST(DxgiAcquirePolicy, DeviceRemovalOrResetRequiresDeviceRebuild)
{
    EXPECT_TRUE(isDeviceLost(DXGI_ERROR_DEVICE_REMOVED));
    EXPECT_TRUE(isDeviceLost(DXGI_ERROR_DEVICE_RESET));
    EXPECT_FALSE(isDeviceLost(DXGI_ERROR_ACCESS_LOST));
    EXPECT_FALSE(isDeviceLost(DXGI_ERROR_INVALID_CALL));
    EXPECT_FALSE(isDeviceLost(E_FAIL));
    EXPECT_FALSE(isDeviceLost(S_OK));
}

/**
 * @brief 钉住驱动挂起与驱动内部错误也按设备丢失处理，其余失败不能误判
 */
TEST(DxgiAcquirePolicy, DriverHungAndInternalErrorRequireDeviceRebuild)
{
    EXPECT_TRUE(isDeviceLost(DXGI_ERROR_DEVICE_HUNG));
    EXPECT_TRUE(isDeviceLost(DXGI_ERROR_DRIVER_INTERNAL_ERROR));
    EXPECT_FALSE(isDeviceLost(E_INVALIDARG));
    EXPECT_FALSE(isDeviceLost(DXGI_ERROR_UNSUPPORTED));
    EXPECT_FALSE(isDeviceLost(S_OK));
}

/**
 * @brief 钉住 DuplicateOutput 的无条件设备丢失错误直接重建，且不再多余地查询移除原因
 */
TEST(DxgiAcquirePolicy, DuplicateFailureDeviceLostCodesRebuildWithoutQueryingReason)
{
    for (const long result: {DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_RESET, DXGI_ERROR_DEVICE_HUNG, DXGI_ERROR_DRIVER_INTERNAL_ERROR})
    {
        int  queryCount = 0;
        const bool rebuild = shouldRebuildAfterDuplicateFailure(result, [&queryCount] {
            ++queryCount;
            return static_cast<HRESULT>(S_OK);
        });
        EXPECT_TRUE(rebuild) << "丢失类错误 0x" << std::hex << result << " 应重建";
        EXPECT_EQ(queryCount, 0) << "丢失类错误不该再查询设备状态";
    }
}

/**
 * @brief 钉住普通 DuplicateOutput 失败不查设备状态、也不误拆适配器
 */
TEST(DxgiAcquirePolicy, DuplicateFailureNonInvalidArgumentNeverQueriesOrRebuilds)
{
    for (const long result: {static_cast<long>(E_FAIL), static_cast<long>(E_ACCESSDENIED), static_cast<long>(DXGI_ERROR_UNSUPPORTED),
                             static_cast<long>(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE), static_cast<long>(DXGI_ERROR_INVALID_CALL),
                             static_cast<long>(DXGI_ERROR_ACCESS_LOST), static_cast<long>(S_OK)})
    {
        int  queryCount = 0;
        const bool rebuild = shouldRebuildAfterDuplicateFailure(result, [&queryCount] {
            ++queryCount;
            return static_cast<HRESULT>(DXGI_ERROR_DEVICE_REMOVED);
        });
        EXPECT_FALSE(rebuild);
        EXPECT_EQ(queryCount, 0);
    }
}

/**
 * @brief 钉住 E_INVALIDARG 只在设备自报丢失类原因时才重建，且恰好查询一次
 */
TEST(DxgiAcquirePolicy, InvalidArgumentRebuildsOnlyWhenDeviceReportsLostReason)
{
    for (const HRESULT reason: {static_cast<HRESULT>(DXGI_ERROR_DEVICE_REMOVED), static_cast<HRESULT>(DXGI_ERROR_DEVICE_RESET),
                                static_cast<HRESULT>(DXGI_ERROR_DEVICE_HUNG), static_cast<HRESULT>(DXGI_ERROR_DRIVER_INTERNAL_ERROR)})
    {
        int  queryCount = 0;
        const bool rebuild = shouldRebuildAfterDuplicateFailure(E_INVALIDARG, [&queryCount, reason] {
            ++queryCount;
            return reason;
        });
        EXPECT_TRUE(rebuild) << "移除原因 0x" << std::hex << reason << " 应触发重建";
        EXPECT_EQ(queryCount, 1);
    }
    for (const HRESULT reason: {static_cast<HRESULT>(S_OK), static_cast<HRESULT>(E_FAIL), static_cast<HRESULT>(DXGI_ERROR_INVALID_CALL),
                                static_cast<HRESULT>(DXGI_ERROR_ACCESS_LOST)})
    {
        int  queryCount = 0;
        const bool rebuild = shouldRebuildAfterDuplicateFailure(E_INVALIDARG, [&queryCount, reason] {
            ++queryCount;
            return reason;
        });
        EXPECT_FALSE(rebuild) << "移除原因 0x" << std::hex << reason << " 是普通 E_INVALIDARG，不该重建";
        EXPECT_EQ(queryCount, 1);
    }
}

/**
 * @brief 钉住全黑帧回落 Qt，其余帧直接交付
 */
TEST(DxgiAcquirePolicy, AllBlackFrameFallsBackToQt)
{
    EXPECT_EQ(resolveFrameDisposition(true), FrameDisposition::FallbackToQt);
    EXPECT_EQ(resolveFrameDisposition(false), FrameDisposition::Deliver);
}
#endif
