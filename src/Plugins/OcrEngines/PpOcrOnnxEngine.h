/**
 * @file PpOcrOnnxEngine.h
 * @brief 基于 ONNX Runtime 与 PP-OCRv6 模型的识别后端
 * @author Gyanis
 * @date 2026-11-14
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Ocr/IOcrEngine.h"

#include <QString>
#include <QStringList>

#include <cstddef>
#include <filesystem>
#include <memory>

namespace GyanisScribe::Plugins
{

    /// 检测模型的固定文件名
    inline constexpr const char *kPpOcrDetModelFileName = "PP-OCRv6_det_small.onnx";

    /// 识别模型的固定文件名
    inline constexpr const char *kPpOcrRecModelFileName = "PP-OCRv6_rec_small.onnx";

    /// 识别字表的固定文件名
    inline constexpr const char *kPpOcrDictFileName = "ppocrv6_dict.txt";

    /**
     * @brief 当前进程可执行体所在目录
     * @return 目录路径；取不到可执行体路径时返回空路径
     * @details 直接向系统查询映像路径，不依赖 QCoreApplication 是否已经创建：
     *          随包的运行库在主程序初始化早期或非 Qt 宿主里也要能按绝对路径加载
     */
    [[nodiscard]] std::filesystem::path ppOcrExecutableDirectory();

    /**
     * @brief 随包 onnxruntime.dll 的绝对路径
     * @return 可执行体目录下的 onnxruntime.dll；取不到可执行体目录时返回空路径
     * @details 这是随包运行库的唯一查找位置：只给绝对路径、不回落到裸模块名，
     *          工作目录或 PATH 里的同名文件不会被加载
     */
    [[nodiscard]] std::filesystem::path ppOcrBundledRuntimeLibraryPath();

    /**
     * @brief 当前进程里仍存活的共享后端数量
     * @return 仍被至少一个引擎实例持有的后端个数
     * @details 给用例核对「同一模型目录的多个引擎只建一套运行环境、会话与字表」；
     *          生产代码不需要调用
     */
    [[nodiscard]] std::size_t ppOcrLiveBackendCount() noexcept;

    /**
     * @brief PaddleOCR 的 PP-OCRv6 后端
     * @details 模型目录里放检测模型、识别模型与字表三件；onnxruntime.dll 只按「环境变量
     *          GYANISSCRIBE_ONNXRUNTIME_DLL 明确指定的路径、可执行体目录下的绝对路径」加载，
     *          后者用 LoadLibraryExW 限定在 DLL 所在目录与系统目录里找依赖，不回落裸模块名，
     *          也不依赖 QCoreApplication；接口表从 OrtGetApiBase 现取，构建时不需要导入库。
     *          同一模型目录的多个引擎实例共享一套 ONNX Runtime 环境、两个会话与字表，
     *          最后释放的实例卸载运行库；共享状态由互斥量保护，不同实例可在不同线程并发识别。
     * @note 模型文件损坏或运行库版本不符不算「没认出字」：recognize() 返回 InternalError
     *       并写明是哪个文件，不能回一个空结果让用户以为图不清楚。
     */
    class PpOcrOnnxEngine final : public Core::IOcrEngine
    {
    public:
        /**
         * @brief 用模型目录构造后端
         * @param modelDirectory 存放三个模型文件的目录，可以尚不存在
         * @details 构造期只做文件检查与运行库加载，不建 ONNX Runtime 会话——
         *          会话创建要读几十 MB 的模型，留到第一次识别时做。同一个模型目录已有
         *          存活的可用后端时直接共享它，不再重复加载运行库与模型
         */
        explicit PpOcrOnnxEngine(std::filesystem::path modelDirectory);

        /**
         * @brief 释放会话、运行环境与运行库句柄
         */
        ~PpOcrOnnxEngine() override;

        /**
         * @brief 固定交回显示名「PaddleOCR」，不随模型目录或运行库状态变；接口语义见 Core::IOcrEngine::name()
         * @return 「PaddleOCR」
         */
        [[nodiscard]] QString name() const override;

        /**
         * @brief 读构造期查出的可用位，三个模型文件与运行库都在位才为真；接口语义见 Core::IOcrEngine::isAvailable()
         * @return true 表示三个模型文件都在、非空，且运行库与接口表都取到了
         */
        [[nodiscard]] bool isAvailable() const override;

        /**
         * @brief 交回构造期记下的那句原因，不在这里重新检查模型；接口契约见 Core::IOcrEngine::unavailableReason()
         * @return 中文「原因 + 替代做法」；可用时为空串
         */
        [[nodiscard]] QString unavailableReason() const override;

        /**
         * @brief 可用时交回 zh-Hans 与 en 两种标签，不可用时交空表；接口语义见 Core::IOcrEngine::supportedLanguages()
         * @return 模型在位时返回 zh-Hans 与 en；不在位时为空表
         * @note 只有识别模型吃这份中英混合字表（检测模型不用字表），两种语言标签走同一条识别路径
         */
        [[nodiscard]] QStringList supportedLanguages() const override;

        /**
         * @brief 先判图尺寸、后端可用性与语言标签，再进 ONNX 会话做检测与识别；接口语义见 Core::IOcrEngine::recognize()
         * @param image 待识别图（物理像素），返回的方框就在这一张图的坐标系里
         * @param language 语言标签，大小写不敏感地匹配本后端的词表，空串按默认语言；结果里记的是词表里的规范写法
         * @return 成功返回结果（一行都没认出来也算成功）
         * @return 失败返回原因：图太小、语言不支持、后端不可用、模型或运行库出错
         * @note 检测框经缩放比例折回原图坐标后裁剪，识别在裁剪图上做，方框始终与原图同系
         */
        [[nodiscard]] Base::Expected<Core::OcrResult> recognize(const QImage &image, const QString &language) override;

    private:
        struct Impl;

        friend std::size_t ppOcrLiveBackendCount() noexcept;

        /// 与其他引擎共享的 ONNX Runtime 资源与识别流程；最后一份释放时卸载运行库
        std::shared_ptr<Impl> m_impl;
    };

} // namespace GyanisScribe::Plugins
