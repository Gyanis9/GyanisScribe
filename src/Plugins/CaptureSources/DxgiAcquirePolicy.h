/**
 * @file DxgiAcquirePolicy.h
 * @brief DXGI 取帧的纯决策层：等待超时、缓存、重开与全黑回落各走哪条路
 * @author Gyanis
 * @date 2026-11-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QtGlobal>

#ifdef Q_OS_WIN

#include <winerror.h>

namespace GyanisScribe::Plugins::Dxgi
{

    /**
     * @brief 一次 AcquireNextFrame 落在哪一档
     */
    enum class AcquireOutcome
    {
        NewFrame,          ///< 拿到了新帧
        CachedFrame,       ///< 桌面这一格没变，交回缓存帧
        FirstFrameMissing, ///< 桌面这一格没变且还没有缓存帧：首帧未就绪
        ReopenDuplication, ///< 重复接口失效，放掉重开一轮
        Failed,            ///< 其余失败，原样上报
    };

    /**
     * @brief 由 AcquireNextFrame 的返回值与缓存状态得出取帧结局
     * @param acquireResult AcquireNextFrame 交回的 HRESULT
     * @param hasCachedFrame 这块屏有没有可交回的上一帧
     * @return 调用方该走的那条路
     * @details 设备调用没法在单测里造假，这一层只钉决策；真机取帧由 DXGI 用例覆盖。
     */
    [[nodiscard]] AcquireOutcome resolveAcquireOutcome(long acquireResult, bool hasCachedFrame) noexcept;

    /**
     * @brief 这次 HRESULT 是否表示 D3D11 设备已经丢失，需要连同设备一起重建
     * @param result D3D11/DXGI 调用交回的 HRESULT
     * @return 设备被移除、重置、驱动挂起（HUNG）或驱动内部错误（DRIVER_INTERNAL_ERROR）时为真；访问丢失等只重开桌面重复的结果为假
     * @details 访问丢失放掉重复接口就能恢复；设备丢失后旧的重复接口与暂存纹理都绑在坏设备上，
     *          只重开重复接口会一直失败，必须释放该适配器的设备及其全部输出资源后重建。
     *          DRIVER_INTERNAL_ERROR 是驱动出错后被系统置为 device-removed 状态的错误码，
     *          HUNG 是设备处于 device-removed 状态时 GetDeviceRemovedReason 可能交回的原因；
     *          两者都按设备丢失处理，否则坏设备会被一直复用。
     */
    [[nodiscard]] bool isDeviceLost(long result) noexcept;

    /**
     * @brief DuplicateOutput 失败后是否应该拆掉并重建该适配器的设备
     * @param duplicateResult IDXGIOutput1::DuplicateOutput 交回的 HRESULT
     * @param queryRemovedReason 查询设备移除原因的可调用对象（生产实现是 ID3D11Device::GetDeviceRemovedReason）
     * @return 设备已丢失或无效时为真；其余 DuplicateOutput 失败为假
     * @details E_INVALIDARG 既涵盖旋转、参数不匹配等普通拒绝，也涵盖设备本身已经无效；
     *          只有设备丢失类错误或 E_INVALIDARG 且设备自报的移除原因属于设备丢失时才重建，
     *          避免普通 E_INVALIDARG 也把整块适配器的输出拆掉重来。
     *          只有 E_INVALIDARG 才会查询移除原因，其余失败不读设备状态。
     */
    template <typename RemovedReasonQuery>
    [[nodiscard]] bool shouldRebuildAfterDuplicateFailure(const long duplicateResult, RemovedReasonQuery &&queryRemovedReason)
    {
        if (isDeviceLost(duplicateResult))
        {
            return true;
        }
        if (duplicateResult != E_INVALIDARG)
        {
            return false;
        }
        return isDeviceLost(static_cast<long>(queryRemovedReason()));
    }

    /**
     * @brief 新帧的处置方式
     */
    enum class FrameDisposition
    {
        Deliver,      ///< 直接交付
        FallbackToQt, ///< 全黑帧，改用 Qt 抓帧一次
    };

    /**
     * @brief 判断一帧要不要回落 Qt
     * @param isAllBlack 这一帧是不是整片全黑
     * @return 回落或直接交付
     * @details 桌面合成切换的瞬间 DXGI 会交回一整帧黑；直接交付会让回溯缓冲存进黑图。
     */
    [[nodiscard]] FrameDisposition resolveFrameDisposition(bool isAllBlack) noexcept;

} // namespace GyanisScribe::Plugins::Dxgi

#endif // Q_OS_WIN
