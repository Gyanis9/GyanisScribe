/**
 * @file RecognitionRunner.h
 * @brief 把一次文字识别放到工作线程上跑，认完把结果送回界面线程
 * @author Gyanis
 * @date 2026-10-10
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Ocr/OcrTypes.h"

#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QString>

#include <optional>
#include <utility>

namespace GyanisScribe::Core
{
    class IOcrEngine;

    /**
     * @brief 一次识别的载荷：成功带来结果，失败带来原因
     */
    using OcrOutcome = Base::Expected<OcrResult>;

    /**
     * @brief 一次识别请求的编号
     * @details 由 request() 单调递增地发出，成功或失败的信号都带着它原样回来；
     *          调用方拿它分辨「这是不是自己最后一次要的那一条」，丢弃已被新请求取代的旧代次结果。
     */
    using OcrRequestId = quint64;

    /**
     * @brief 识别的线程搬运工
     * @details 后端是同步接口，一次要跑几十到上千毫秒；本类把它放到 Qt 的全局线程池上跑，
     *          结果由 QFutureWatcher 送回界面线程，调用方只接信号。
     *          同一时间只跑一条：后端自己带可变状态（PaddleOCR 的会话在首次识别时创建并复用），
     *          并发调同一个后端不是线程安全的。
     */
    class RecognitionRunner : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 绑一个识别后端
         * @param engine 后端；本类不拥有它，它必须活到本对象析构之后——工作线程认字用的是它的指针
         * @param parent Qt 父对象，可空
         */
        explicit RecognitionRunner(IOcrEngine &engine, QObject *parent = nullptr);

        /**
         * @brief 析构前先拆回接线，再等手上那条识别跑完
         * @details 不等就是让工作线程在引擎析构之后继续用它；拆线是防止等待期间结果正好落地，
         *          finished 打在正在析构的对象上。
         */
        ~RecognitionRunner() override;

        RecognitionRunner(const RecognitionRunner &)            = delete;
        RecognitionRunner &operator=(const RecognitionRunner &) = delete;

        /**
         * @brief 认一张图
         * @param image 原图，按值带走：QImage 的写只许发生在界面线程，跨线程只带读数
         * @param language 语言标签，取值来自后端的 supportedLanguages()
         * @return 这一次请求的编号；它随带编号的成功/失败信号原样回来
         * @details 手上一条还没认完时不排队堆叠，只把最新这一条攒着：用户换了语言或重新截了图，
         *          旧那一条的成品已经没有意义。被攒下的旧请求不会就此消失：它跑完时仍会先带着
         *          自己的编号发一次结果，接编号的调用方据此认出它不是当前要的那一条。
         */
        OcrRequestId request(const QImage &image, const QString &language);

    signals:
        /**
         * @brief 一次识别认完了
         * @param image 发出请求时那一张，结果里的方框与它同系；不含期间换上的新图
         * @param language 发出请求时那门语言
         * @param result 识别结果，一行都没认出来也走这里
         * @note 两个信号都在界面线程上发，所以载荷按引用带出不需要注册元类型
         */
        void succeeded(const QImage &image, const QString &language, const OcrResult &result);

        /**
         * @brief 一次识别失败了
         * @param error 后端给的中文原因（含下一步怎么做）
         */
        void failed(const Base::Error &error);

        /**
         * @brief 一次识别认完了，带着发出请求时的那一个编号
         * @param requestId request() 当时返回的编号
         * @param image 发出请求时那一张，结果里的方框与它同系
         * @param language 发出请求时那门语言
         * @param result 识别结果，一行都没认出来也走这里
         * @details 与 succeeded 同时发出、载荷相同，只多带一个编号：需要丢弃旧代次的调用方
         *          接这一条，按编号对账；只关心单飞的调用方仍可接 succeeded。
         */
        void succeededForRequest(OcrRequestId requestId, const QImage &image, const QString &language, const OcrResult &result);

        /**
         * @brief 一次识别失败了，带着发出请求时的那一个编号
         * @param requestId request() 当时返回的编号
         * @param error 后端给的中文原因（含下一步怎么做）
         * @details 与 failed 同时发出、载荷相同，只多带一个编号。
         */
        void failedForRequest(OcrRequestId requestId, const Base::Error &error);

    private:
        /// 攒着的一条：编号、图与语言一起留着，轮到时原样带回来
        struct PendingRequest
        {
            OcrRequestId id;       ///< 这一条的编号
            QImage       image;    ///< 这一条要认的图
            QString      language; ///< 这一条要用的语言
        };

        /// 起一条线程去认，并把这一次的图与语言记下来，结果回来时按原样配走
        void start(const QImage &image, const QString &language);

        /// 把手上的结果发出去；攒着新请求就立刻按新请求再认一次
        void deliver();

        IOcrEngine                    &m_engine;          ///< 识别后端，不拥有
        QFutureWatcher<OcrOutcome>     m_watcher;         ///< 工作线程结果的回接点
        QImage                         m_runningImage;    ///< 正在认的那一张
        QString                        m_runningLanguage; ///< 正在认的那一门语言
        OcrRequestId                   m_runningRequestId = 0; ///< 正在认的那一条的编号
        std::optional<PendingRequest>  m_pending;         ///< 忙时攒下的最新一条，后到的说了算
        OcrRequestId                   m_lastRequestId = 0; ///< 上一个发出的编号，只增不减
    };

} // namespace GyanisScribe::Core
