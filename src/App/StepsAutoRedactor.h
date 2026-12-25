/**
 * @file StepsAutoRedactor.h
 * @brief 批量扫步骤截图并覆写命中的那些
 * @author Gyanis
 * @date 2026-11-12
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"

#include <QFutureWatcher>
#include <QObject>
#include <QtGlobal>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

class QImage;

namespace GyanisScribe::Plugins
{
    struct BarcodeReading;
}

namespace GyanisScribe::Core
{
    class IOcrEngine;
    class ISettingsStore;
    struct OcrResult;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::App
{
    /**
     * @brief 步骤截图的批量打码器
     * @details 逐张识别、命中即用马赛克覆写原文件；没命中的不动，读不出来或写不进去的记失败并保留原图。
     *          读图、识别、打码与写盘整批都在 Qt 线程池里完成，界面线程只接收最终计数。
     *          批扫独占自己的识别后端，不与画布那条共用；析构会等当前一批收尾。
     */
    class StepsAutoRedactor : public QObject
    {
        Q_OBJECT

    public:
        /// 码识别函数的错误通道承载缺后端、识别异常等失败，供批扫决定跳过还是整张记失败
        using BarcodeReader = std::function<GyanisScribe::Base::Expected<std::vector<GyanisScribe::Plugins::BarcodeReading>>(const QImage &)>;

        /**
         * @brief 生产构造
         * @param settings 配置来源
         * @param integration 平台能力来源，后端选型用
         * @param parent Qt 父对象
         */
        StepsAutoRedactor(GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::Platform::IPlatformIntegration &integration, QObject *parent = nullptr);

        /**
         * @brief 用例注入构造
         * @param settings 配置来源
         * @param engine 识别后端，所有权移入
         * @param parent Qt 父对象
         * @param barcodeReader 仅用例注入的码识别函数；为空时走生产实现
         */
        StepsAutoRedactor(GyanisScribe::Core::ISettingsStore &settings, std::unique_ptr<GyanisScribe::Core::IOcrEngine> engine, QObject *parent = nullptr,
                         BarcodeReader barcodeReader = {});

        /**
         * @brief 析构
         * @note 声明在头、定义在 .cpp：协调器与识别后端只前向声明，内联析构会在别的 TU 里对不完整类型求 sizeof
         */
        ~StepsAutoRedactor() override;

        /**
         * @brief 一张待处理的步骤截图
         * @details 图本身是物理像素，条码扫描线扩边与马赛克块按逻辑像素算，所以要带上截图所在屏的缩放因子。
         */
        struct StepImage
        {
            std::filesystem::path path;                 ///< 截图文件路径
            qreal                 devicePixelRatio = 1.0; ///< 截图所在屏的缩放因子（物理像素 / 逻辑像素）
        };

        /**
         * @brief 跑一批
         * @param images 要处理的截图：文件路径与所在屏的缩放因子
         * @param done 全部结束后的回调：扫了几张、打了几张、失败几张；前三次参数同步完成时
         *             最后一次参数是原样属于该批次的命中下标（可能为空）
         * @details 回调整批只触发一次：一张都没有或上一批没跑完时同步触发，否则在后台一批做完后
         *          于本对象的线程触发。比对路径更省的是刷新缩略图只读命中下标；同步完成的批次
         *          若只因上一批还在跑而没有扫出结果，命中下标为空，不能据此认定没有任何敏感信息。
         *          调用方不要在回调里销毁本对象。上一批没跑完时这一批不排队：当场收尾，
         *          回调里的读数属于正在跑的那一批，不是新一批的执行结果。
         */
        void run(std::vector<StepImage> images, std::function<void(int scanned, int redacted, int failed, const std::vector<std::size_t> &redactedIndices)> done);

        /// 现在有没有一批在跑
        [[nodiscard]] bool isRunning() const noexcept;

    private:
        /// 后台一批的最终计数，随 future 交回界面线程
        struct BatchOutcome
        {
            int scanned  = 0; ///< 这一批共有几张
            int redacted = 0; ///< 打了几张
            int failed   = 0; ///< 失败几张
            std::vector<std::size_t> redactedIndices; ///< 实际覆写的截图下标，供调用方只刷新这些缩略图
        };

        /// 后台一批做完了：取回计数并收尾
        void finishBatch();

        GyanisScribe::Core::ISettingsStore             &m_settings;           ///< 配置来源，不拥有
        GyanisScribe::Platform::IPlatformIntegration   *m_integration = nullptr; ///< 生产构造的平台能力来源，不拥有
        std::unique_ptr<GyanisScribe::Core::IOcrEngine> m_engine;           ///< 批扫独占的后端，首次用到时建
        BarcodeReader                                 m_barcodeReader;       ///< 仅用例替换码识别；生产路径留空用 readBarcodes
        QFutureWatcher<BatchOutcome>                 m_watcher;             ///< 后台任务的回接点
        int                                           m_total    = 0;       ///< 这一批共有几张
        int                                           m_redacted = 0;       ///< 打了几张
        int                                           m_failed   = 0;       ///< 失败几张
        std::vector<std::size_t>                      m_redactedIndices;    ///< 本次实际覆写的下标
        std::function<void(int, int, int, const std::vector<std::size_t> &)> m_done; ///< 收尾回调
        bool                                          m_running  = false;   ///< 是否在跑
    };

} // namespace GyanisScribe::App
