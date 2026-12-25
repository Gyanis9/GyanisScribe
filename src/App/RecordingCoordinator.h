/**
 * @file RecordingCoordinator.h
 * @brief 录屏这一族从控制器里搬出来的落脚处
 * @author Gyanis
 * @date 2026-10-16
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Record/RecorderConfig.h"
#include "Gui/Controls/Toast.h"

#include <QObject>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>

#include <memory>

class QTimer;

namespace GyanisScribe::Core
{
    class IScreenCaptureSource;
    class ISettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class IconProvider;
    class RecordingHud;
} // namespace GyanisScribe::Gui

namespace GyanisScribe::Platform
{
    class IPlatformIntegration;
} // namespace GyanisScribe::Platform

namespace GyanisScribe::Plugins
{
    class FfmpegRecordingEncoder;
    class RecordingService;
} // namespace GyanisScribe::Plugins

namespace GyanisScribe::App
{

    /**
     * @brief 一次起录要的全部外部输入；其余参数仍从设置读
     * @details 覆盖层与工具栏知道用户点的是哪一块，设置里那一档录制范围只是上一次的选择；
     *          这两处打架时以调用方给的为准，屏名也一并带上，免得录到别的显示器上。
     *          ponytail: RecordMode::Window 走不了这条路——请求里没有窗口句柄，配上它会被参数校验以
     *          InvalidArgument 挡下（不会悄悄录错，但也不会录成功）；真要在指定窗口上起录，
     *          先给本结构体加一个 windowHandle 字段，再让 makeConfig 的那一支接上。
     */
    struct RecordingStartRequest
    {
        GyanisScribe::Core::RecordMode mode = GyanisScribe::Core::RecordMode::FullScreen; ///< 录制范围那一档
        QString                        screenName;                                        ///< 录哪块屏，由调用方点名；留空会被参数校验挡下
        QRect                          region;                                            ///< 选区模式下的矩形；其余档不看它
    };

    /**
     * @brief 录屏一轮的整套动作：配置取自设置 → 起服务 → 控制条与倒计时 → 收尾交成品
     * @details 只做录屏自己的事：托盘那一行读数走 recordingStatusChanged，成品归档走 finished，
     *          要说给用户的话走 messageForUser——三样都交回控制器，它才知道该接到谁身上。
     */
    class RecordingCoordinator : public QObject
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造
         * @param captureSource 抓帧来源，交给录屏服务
         * @param integration 平台能力（前台窗口那一档录窗口要用）
         * @param settings 录制参数与输出目录从这里读
         * @param icons 控制条的图标出口
         * @param parent Qt 父对象
         */
        RecordingCoordinator(GyanisScribe::Core::IScreenCaptureSource &captureSource, GyanisScribe::Platform::IPlatformIntegration &integration,
                             GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::Gui::IconProvider &icons, QObject *parent = nullptr);

        /**
         * @brief 构造：录屏服务由调用方交进来
         * @param captureSource 抓帧来源，交给录屏服务
         * @param integration 平台能力（前台窗口那一档录窗口要用）
         * @param settings 录制参数与输出目录从这里读
         * @param icons 控制条的图标出口
         * @param service 录屏服务本体，所有权转给协调器
         * @param parent Qt 父对象
         * @note 这一支不建编码器：service 拿着的编码器与抓帧来源都要活过本对象。
         */
        RecordingCoordinator(GyanisScribe::Core::IScreenCaptureSource &captureSource, GyanisScribe::Platform::IPlatformIntegration &integration,
                             GyanisScribe::Core::ISettingsStore &settings, GyanisScribe::Gui::IconProvider &icons, std::unique_ptr<GyanisScribe::Plugins::RecordingService> service,
                             QObject *parent = nullptr);

        /**
         * @brief 析构
         * @note 声明在头、定义在 .cpp：两个成员的唯一指针各指着一个只前向声明的类型
         *       （编码器与服务），析构要在类型完整的 TU 里实例化——否则别的 TU 里
         *       内联析构会让 clang/GCC 报 sizeof 应用在不完整类型上（MSVC 默认放过，口径不一）。
         */
        ~RecordingCoordinator() override;

        /**
         * @brief 一次按下：空闲时开始这一轮（含倒计时与控制条），在录或暂停时收尾并保存
         * @details 两个方向合成一个入口，是因为热键、托盘菜单与控制条上的停止键按的都是同一个键，
         *          三处各写一份「现在该开始还是该停」就会三处各有一套判据。
         *          起不来时（参数装配不出或服务拒收）发一条 Danger 提示说明原因。
         */
        void toggle();

        /**
         * @brief 现在能不能起一轮新的
         * @return true 表示空闲、上一轮失败，或上一轮的成品已经编码完
         * @details 覆盖层按这一格决定起录按钮能不能按；上一轮还在编码时按下去只会把错误码弹给用户。
         */
        [[nodiscard]] bool isIdle() const noexcept;

        /**
         * @brief 这一轮是不是正在进行（含倒计时）
         * @return true 表示倒计时、录制中或暂停中
         */
        [[nodiscard]] bool isRecording() const noexcept;

        /**
         * @brief 按调用方点名的那一档范围起录，不起时把原因交回去
         * @param request 录制范围、屏名与选区
         * @return 起录成功为空；忙或参数装配不出来时带回原因
         * @details 与 toggle() 共用同一段起录动作（控制条、倒计时、参数装配都在里面），
         *          区别只有两点：范围来自 request 而不是设置，且「还没收尾」只回错误码、不自己弹提示——
         *          那一档弹不弹、弹什么由调用方决定；除此之外的失败（参数装配不出或服务拒收）
         *          都在本入口里发且只发一条 Danger 提示「无法开始录屏：{原因}」，调用方不必再发。
         */
        [[nodiscard]] GyanisScribe::Base::Expected<void> startRecording(const RecordingStartRequest &request);

        /// 取消这一轮：临时帧与中间音频都删掉，不出成品（成功那一路由服务的 aborted 信号回到 handleAborted，收尾只有一处）
        void cancel();

        /**
         * @brief 控制条现在是不是摆在屏幕上
         * @return true 表示控制条可见；收起或关闭之后返回 false
         */
        [[nodiscard]] bool isHudVisible() const noexcept;

        /// 换主题后让控制条按名字重取图标（控制条不在时什么都不做）
        void refreshThemeIcons();

        /**
         * @brief 本轮参数装配的结果，只给用例看
         * @return 与 toggle() 起录前拼出来的那一份是同一条路径
         * @note 产品代码不许调：它绕过起录，只为让用例能在不起录的前提下判「这一轮带不带这一路声音」；
         *       它只读设置，不反映 startRecording(request) 对 mode/screenName/region 的覆盖。
         */
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Core::RecorderConfig> configForTesting() const;

    signals:
        /// 要说给用户的一句话（由控制器决定用气泡还是落日志）
        void messageForUser(const QString &message, GyanisScribe::Gui::ToastKind kind);
        /// 托盘那一行读数：秒数与是否暂停；-1 表示没在录（交还给贴图张数那一档）
        void recordingStatusChanged(int seconds, bool paused);
        /// 成品落盘：控制器据此记进历史（尺寸取这一轮自己那份，见 handleFinished 的注释）
        void finished(const QString &outputPath, const QSize &frameSize);

    private:
        /// 把服务的信号接到本类的收尾口上：两个构造共用这一份连接
        void connectService();

        /**
         * @brief 按设置拼一份录制配置；读不出或做不出来的那几档一律交回原因，不替用户挑一档
         * @param request 起录请求；为空时录制范围按设置里那一档来（toggle() 走这一支）
         * @return 参数装配结果
         * @details 除录制范围那一档之外，其余参数两条路径完全一样。
         */
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Core::RecorderConfig> makeConfig(const RecordingStartRequest *request = nullptr) const;

        /**
         * @brief 起一轮：摆控制条、读倒计时、叫服务开工
         * @param config 这一轮的完整参数
         * @return 起来了为空；服务起不来时带回原因（提示已在里面发过）
         */
        [[nodiscard]] GyanisScribe::Base::Expected<void> startRound(const GyanisScribe::Core::RecorderConfig &config);

        /**
         * @brief 起录失败时的统一出口：记一条错误日志并发一条 Danger 提示
         * @param error 起不来的原因；code 为 Busy 的那一档不走这里（调用方只收错误码，不弹提示）
         * @details toggle()、startRecording() 的参数装配失败与 startRound() 的服务拒收都从这里说给用户，
         *          文案、级别只有这一份，免得两条入口一条弹了一条没弹。
         */
        void announceStartFailure(const GyanisScribe::Base::Error &error);

        /// 摆出控制条：一轮一扇，已经在屏幕上就抬起原来那一扇，不另开
        /// @return true 表示控制条已显示；当前平台不能排除捕获时为 false，控制条保持隐藏
        [[nodiscard]] bool showHud();
        /// 收起并销毁控制条；随它一起停掉每秒读数
        void hideHud();
        /// 把当前秒数与暂停状态推给控制条（只改读数，不重建控件）
        void updateHud();

    protected:
        /**
         * @brief 这一轮录哪块屏
         * @return 先按光标位置取屏，光标不在任何一块屏上时退回主屏；一块屏都没有时返回空串
         * @details 生产实现跟着光标走，多屏机器上人在副屏干活时录的才是眼前那块。
         *          留成可覆写只为用例：离屏平台给不出屏名，而录屏参数必须带屏名。
         */
        [[nodiscard]] virtual QString recordingScreenName() const;

    private:
        /**
         * @brief 编码完成：收起控制条、按需报一句没带上声音、把成品交回控制器归档
         * @param outputPath 成品路径（显示文本）
         * @param frameSize 这一轮的录屏区尺寸
         */
        void handleFinished(const QString &outputPath, const QSize &frameSize);

        /// 录屏中止：收起控制条并把原因说给用户
        void handleFailed(const QString &reason);

        /// 取消完成：收起控制条并说清「这一段没有成品」
        void handleAborted();

        GyanisScribe::Core::IScreenCaptureSource                      &m_captureSource;                ///< 抓帧来源，不拥有
        GyanisScribe::Platform::IPlatformIntegration                  &m_integration;                  ///< 平台能力，不拥有
        GyanisScribe::Core::ISettingsStore                            &m_settings;                     ///< 录制参数来源，不拥有
        GyanisScribe::Gui::IconProvider                               &m_icons;                        ///< 控制条图标出口，不拥有
        std::shared_ptr<GyanisScribe::Plugins::FfmpegRecordingEncoder> m_encoder;                      ///< 编码那一步（ffmpeg 子进程），与服务共享所有权
        std::unique_ptr<GyanisScribe::Plugins::RecordingService>       m_service;                      ///< 录屏服务，一轮一个会话
        QPointer<GyanisScribe::Gui::RecordingHud>                      m_hud;                          ///< 录屏控制条，一轮一个、收起即销毁
        QTimer                                                        *m_ticker             = nullptr; ///< 每秒推一次读数；随控制条一起起停
        int                                                            m_countdownRemaining = 0;       ///< 倒计时剩余整秒，推给控制条的大字
    };

} // namespace GyanisScribe::App
