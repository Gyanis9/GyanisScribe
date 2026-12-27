/**
 * @file AnnotationView.h
 * @brief 标注视图：显示画布与图形，并把鼠标的画与拖转给引擎
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Core/Annotation/IAnnotationEngine.h"
#include "Core/Capture/ScreenUtils.h"
#include "Core/Pick/PickGeometry.h"
#include "Base/Types.h"

#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRegion>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QWidget>

#include <array>
#include <cstddef>
#include <memory>

// 头里只留前置声明：把 windows.h 带进每个包含 AnnotationView 的翻译单元，
// 会泄漏 near/far 等旧宏，别的用例连变量名都不能用。
#ifdef Q_OS_WIN
struct HWND__;
using HWND = HWND__ *;
#endif

class QEnterEvent;
class QEvent;
class QHideEvent;
class QResizeEvent;
class QShowEvent;
class QTextEdit;
class QWheelEvent;

namespace GyanisScribe::Gui
{

    /// 缩放手柄的边长，控件像素：太小点不着、太大盖住图形本身
    inline constexpr int kHandleSizeWidget = 7;

    /// 旋转手柄离选中框上边中点的距离，控件像素
    inline constexpr int kRotateHandleOffsetWidget = 24;

    /// 抓住手柄的判定半径，控件像素：手柄很小，不给余量就抓不住
    inline constexpr int kHandleHitRadiusWidget = 8;

    /// 本地裁剪的最小宽高，逻辑像素：再小就看不清画布，也点不中下一枚抓点
    inline constexpr int kMinimumCropSide = 8;

    /**
     * @brief 控件坐标换算到画布逻辑坐标
     * @param widgetPoint 控件内坐标
     * @param displayRect Core::displayRectFor 的结果
     * @param canvasLogicalSize 画布逻辑尺寸
     * @return 画布逻辑坐标；落在画布外的部分夹到边缘
     * @note 夹住而不是拒绝：拖出画布边缘的意思是画到边界，报「参数不合法」只会让画笔在边缘卡住
     */
    [[nodiscard]] QPoint toCanvasPoint(const QPoint &widgetPoint, const QRect &displayRect, const QSize &canvasLogicalSize);

    /**
     * @brief 画布逻辑坐标换算回控件坐标
     * @param canvasPoint 画布逻辑坐标
     * @param displayRect Core::displayRectFor 的结果
     * @param canvasLogicalSize 画布逻辑尺寸
     * @return 控件内坐标，供行内输入框这类别墅控件定位
     */
    [[nodiscard]] QPoint toWidgetPoint(const QPoint &canvasPoint, const QRect &displayRect, const QSize &canvasLogicalSize);

    /**
     * @brief 标注视图
     * @details 视图不认识工具栏也不认识窗口：它只做两件事——把画布与图形画出来，
     *          把鼠标的按下/移动/抬起转成引擎的起笔/行进/收笔（或选中后的拖动）。
     *          每帧都直接画底图 + 图形，不走 exportImage：导出只烘已落定的图形，
     *          屏显要立刻看到在途那一条，两条路分开才不会让预览改变最终产物。
     * @note 按下的优先顺序：选中框的手柄 → 命中已有图形（`Ctrl` 反选、`Shift` 加选、裸按单选并拖）
     *        → 画布边界抓点 → 空白处起笔。画布抓点排在图形命中之后：贴着画布边缘的图形仍可先选中。
     *        点空白会先清掉选中：选框不该留着指向「刚才那条」。
     *        因此「在已有图形内部再画一个」做不到——需求列的那几件工具里没有独立的选择工具，
     *        真要给就得先补一档工具种类。
     */
    class StageBorderOverlay;
    class StageBorderWindow;
    class StageGpuPresenter;

    class AnnotationView : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造视图并接上引擎的变更通知
         * @param engine 标注引擎，所有权在宿主，必须活过本视图
         * @param parent Qt 父对象
         */
        explicit AnnotationView(Core::IAnnotationEngine &engine, QWidget *parent = nullptr);

        /// 析构要在 .cpp 里定义：StageBorderWindow 此刻还是不完整类型
        ~AnnotationView() override;

        AnnotationView(const AnnotationView &)            = delete;
        AnnotationView &operator=(const AnnotationView &) = delete;

        /**
         * @brief 画布的逻辑尺寸
         * @return 引擎当前画布的 logicalSize
         */
        [[nodiscard]] QSize sizeHint() const override;

    protected:
        /**
         * @brief 绘制底图、全部图形与选框
         * @param event Qt 绘制事件
         */
        void paintEvent(QPaintEvent *event) override;

        /**
         * @brief 鼠标按下：命中已有图形就选中，否则起笔
         * @param event 按下事件
         */
        void mousePressEvent(QMouseEvent *event) override;

        /**
         * @brief 鼠标移动：行进或拖动选中项
         * @param event 移动事件
         */
        void mouseMoveEvent(QMouseEvent *event) override;

        /**
         * @brief 鼠标抬起：收笔入栈或结束拖动
         * @param event 抬起事件
         */
        void mouseReleaseEvent(QMouseEvent *event) override;

        /**
         * @brief 双击一条已放下的文字：原地把它重新打开来改
         * @param event 双击事件
         * @details 判据是「命中的那一条是文字图形」且此刻没有在途笔画或输入框：文字工具正等着
         *          输入新文字时，第二次按下不该被当成重编，否则会把刚要落定的那条改掉。
         */
        void mouseDoubleClickEvent(QMouseEvent *event) override;

        /**
         * @brief 滚轮：线宽工具调粗细，其余情况平移画布
         * @param event 滚轮事件
         * @details 优先级：`Shift` + 纵向滚轮始终是横滚平移；当前工具吃线宽、指针在画布上且是裸纵向滚轮时，
         *          改发 widthStepRequested 并由视图吃掉事件（不足一格或已到两端也不平移，避免冲突）；
         *          高精度滚轮的不足一格余量会累计到下一拍再走档。其余（不吃线宽的工具、指针在画布外、
         *          横滚）按固定逻辑像素平移，只有画布比视口长的那个轴会动。
         */
        void wheelEvent(QWheelEvent *event) override;

        /**
         * @brief 视口尺寸变了，把平移偏移夹回新的可动范围
         * @param event 尺寸事件
         * @details 视口大小决定了画布还整不整块看得见，裁剪抓点的悬停判定要跟着重算。
         */
        void resizeEvent(QResizeEvent *event) override;

        /**
         * @brief 视图藏起来了：原生边框窗与回退子控件一起藏，别把边框留在桌面上
         * @param event 隐藏事件
         * @details 只隐藏、不销毁原生窗：最小化再恢复时还要接着用同一扇。
         */
        void hideEvent(QHideEvent *event) override;

        /**
         * @brief 视图重新露面：全屏层还在就把边框窗重新摆出来并对齐选框
         * @param event 显示事件
         * @details 原生窗在 setFrozenStage 里先于顶层窗口露面就建好了，顶层真正显示后
         *          要在这一声里再 show 一次，否则它可能跟着尚未露面的属主一起被藏掉。
         */
        void showEvent(QShowEvent *event) override;

        /**
         * @brief 光标进入视图：放行裁剪抓点的悬停判定
         * @param event 进入事件
         * @details 指针没进过视图时任何重绘都不该摆出抓点，进来才允许按位置判。
         */
        void enterEvent(QEnterEvent *event) override;

        /**
         * @brief 光标离开视图：把裁剪抓点收起来
         * @param event 离开事件
         * @details 离开之后「离哪条边最近」不再有意义，这里按「不在视图内」重算一次，
         *          之后任何重绘触发都不会按旧位置把抓点亮回来。
         */
        void leaveEvent(QEvent *event) override;

        /**
         * @brief 拦行内输入框的 Esc、Ctrl+回车与失焦
         * @param watched 被观察对象
         * @param event 事件
         * @return 处理掉了返回 true
         * @details 三者都不是 QTextEdit 的信号，只能靠事件过滤器接，且都要抢在它自己处理之前：
         *          多行输入里回车只负责换行，提交改由 Ctrl+回车承担（按晚了就先插进一个换行）；
         *          点到画布、工具栏或别的窗口算「就这些字」，与单行时代 QLineEdit 的
         *          editingFinished 同解。不接的话按 Esc 会穿到窗口去关掉整轮标注。
         */
        bool eventFilter(QObject *watched, QEvent *event) override;

    signals:
        /**
         * @brief 本地裁剪提交完成：画布已经缩小，已有标注按同一位移搬过
         * @param localCanvasRect 裁剪后画布在旧画布里的局部逻辑矩形
         * @details 视图只报这一块；宿主按自己的捕获区域换算并记账，不重抓。
         */
        void canvasCropped(const QRect &localCanvasRect);

        /**
         * @brief 「选择」档按在图内空白、且手指已经挪过手抖阈值：开始整体挪窗
         * @param globalPressPoint 按下时的全局坐标，宿主按它算位移
         * @details 视图只报手指的位置；窗口怎么挪、什么时候重绘由宿主决定。
         */
        void windowMoveStarted(const QPoint &globalPressPoint);

        /// 挪窗途中每次移动都报一次当前全局坐标：宿主按 16ms 一拍合并落几何
        void windowMoveRequested(const QPoint &globalPoint);

        /// 挪窗松手：宿主冲刷最后一帧，并把选区落到最终窗口几何上
        void windowMoveFinished();

        /// 全屏选框层首帧画完：宿主据此收起初始遮罩，交接过程中不露实时桌面
        void firstFramePainted();

        /// 全屏选框层里选框正在被拖动：每帧报一次新选框，工具栏与信息面板跟着重摆
        void stageSelectionMoved(const QRect &globalSelection);

        /**
         * @brief 全屏选框层里选框落定：新画布已从冻屏裁好，标注与撤销历史都留着
         * @param globalSelection 提交后的选框，全局逻辑坐标
         * @details 宿主据此更新捕获区域与区域历史，不重抓屏
         */
        void selectionCommitted(const QRect &globalSelection);

        /**
         * @brief 画布上滚轮要求把当前线宽走几档：正数加粗、负数变细
         * @param steps 档数（一格滚轮 = ±1）
         * @details 视图只报档数，夹到两端与落到滑块/引擎由宿主交工具栏处理；视图不认识工具栏。
         */
        void widthStepRequested(int steps);

    public:
        /**
         * @brief 放弃这一趟挪窗：清掉图内空白按下的两个标志并把光标交回箭头
         * @details 宿主在松手冲刷之后与收场时各调一次。标志留着的话，下一次鼠标划进视图
         *          会按上一轮记下的起点接着搬窗，看起来像窗口自己跟着指针跑。
         */
        void cancelWindowMove();

        /**
         * @brief 把按下就走的拖动画到「松手」收口：平移冲刷最后一帧，本地裁剪按当前矩形提交
         * @details 窗口失活时收不到鼠标抬起，按下时立的标志会一直留着。回来之后指针一划就按
         *          旧起点接着拖，看起来像画布自己跟着走。没在拖的时候什么也不做。
         */
        void cancelInterruptedDrags();

        /**
         * @brief 装上这一轮预览用的圆角半径
         * @param logicalRadius 逻辑半径；0 表示圆角关着，不画角上的遮罩
         */
        void setCaptureCornerRadius(int logicalRadius);

        /**
         * @brief 装上这一轮的放大镜视野档
         * @param view 视野档；off 只收像素插图，读数条仍在
         */
        void setMagnifierView(Core::MagnifierView view);

        /// 本地裁剪拖动时放大镜像素插图的矩形（控件坐标）；不画时为空
        [[nodiscard]] QRect cropMagnifierRectForTesting() const;

        /// 本地裁剪拖动时放大镜读数条的矩形（控件坐标）；不画时为空
        [[nodiscard]] QRect cropMagnifierReadoutRectForTesting() const;

        /// 本地裁剪拖动时读数条上那一行字：报的是这一块新范围，不是画布本身
        [[nodiscard]] QString cropReadoutTextForTesting() const;

        /**
         * @brief 空格此刻是否按着
         * @param active true 表示按住空格：任何工具档下的左拖都改成平移画布
         * @details 空格由窗口转发进来：焦点在行内输入框时按键先被输入框吃掉，这里就不会被置起。
         */
        void setSpacePanActive(bool active);

        /// 把平移偏移夹回可动范围；画布换了尺寸时先清零，免得新画布一开窗就停在旧位置上
        void clampPanOffset();

        /**
         * @brief 按「指针不在视图内」收起裁剪抓点
         * @details 离场与新一轮开窗都走这里。只清显形位而不清位置的话，下一次重绘还会按
         *          上一轮留下的坐标把抓点亮回来。
         */
        void resetCanvasGripHover();

        /// 画布此刻的平移偏移，逻辑像素
        [[nodiscard]] QPoint panOffsetForTesting() const noexcept;

        /// 裁剪抓点此刻是否显形：只在选择档、画布整块看得见、光标贴着画布边界时为真
        [[nodiscard]] bool canvasGripsVisibleForTesting() const noexcept;

        /// 画布此刻在控件里的矩形
        [[nodiscard]] QRect canvasDisplayRectForTesting() const;

        /**
         * @brief 进入全屏静止选框层：整屏冻帧 + 初始选框
         * @param frozen 整屏冻帧（屏幕坐标上的静态背景）
         * @param globalSelection 初始选框，全局逻辑坐标
         */
        void setFrozenStage(const Base::FrozenScreen &frozen, const QRect &globalSelection);

        /// 退出全屏选框层，回到小窗模型
        void clearFrozenStage();

        /**
         * @brief 全屏阶段底交给原生 GPU 层，本视图只铺一层 alpha 1 的黑
         * @param active true 时 paintEvent 不再画阶段内容，也不改小窗路径
         * @details 透明底让下面的 GPU 窗透上来，alpha 1 又让鼠标命中留在 Qt 窗上；
         *          正式接线由 setFrozenStage 自己准备 GPU 层，本开关只给拓扑用例用。
         */
        void setGpuStageActive(bool active);

        /// 视图此刻是否把阶段底让给了 GPU 层（只给用例用）
        [[nodiscard]] bool gpuStageActiveForTesting() const noexcept;

#ifdef Q_OS_WIN
        /// 本视图持有的 GPU 阶段窗句柄；GPU 层没接管时为 nullptr（只给用例用）
        [[nodiscard]] HWND gpuStageWindowForTesting() const noexcept;

        /// 生产路径是否成功把 GPU 层排除出屏幕捕获；不支持时只降级，仍会上屏（只给用例用）
        [[nodiscard]] bool gpuStageCaptureExcludedForTesting() const noexcept;

        /// 标注纹理累计重建次数：纯拖动/缩放不该按节拍重建（只给用例用）
        [[nodiscard]] std::size_t gpuAnnotationsBuildCountForTesting() const noexcept;

        /// 标注纹理此刻的内容：图形、选中框与手柄都画在这张图上，坐标原点是画布左上（只给用例用）
        [[nodiscard]] QImage gpuAnnotationsForTesting() const;

        /// 标注纹理累计局部重绘次数与累计重绘像素数（只给用例用）
        [[nodiscard]] std::size_t gpuAnnotationsPartialRepaintCountForTesting() const noexcept;
        [[nodiscard]] quint64 gpuAnnotationsRepaintedPixelsForTesting() const noexcept;

        /// 透传 GPU 窗的标注纹理上传计数：整张重建 / 子矩形更新 / 累计上传像素（只给用例用）
        [[nodiscard]] quint64 gpuAnnotationsFullUploadCountForTesting() const noexcept;
        [[nodiscard]] quint64 gpuAnnotationsPartialUploadCountForTesting() const noexcept;
        [[nodiscard]] quint64 gpuAnnotationsUploadedPixelsForTesting() const noexcept;
#endif

        /// 让本轮全屏层跳过 GPU 层、直接走 Qt 阶段路径（只给用例用）
        void setGpuStageFailureForTesting(bool fail);

        /**
         * @brief 换上重新抓到的整屏冻屏
         * @param frozen 新冻屏：逻辑尺寸、倍比与屏名要与本轮一致
         * @details 只换背景这一份，选框、画布原点与图形都不动；首帧交接已经完成，不重报。
         *          原生边框窗按新的逻辑尺寸/倍比重新 configure 并重新同步，刷新后不会停在旧几何上。
         */
        void refreshFrozenScreen(const Base::FrozenScreen &frozen);

        /// 当前是否在全屏静止选框层
        [[nodiscard]] bool frozenStageActiveForTesting() const noexcept;

        /// 全屏选框层的选框（全局逻辑坐标）
        [[nodiscard]] QRect stageSelectionForTesting() const;

        /// 最后一次绘制事件实际重绘的区域（只给用例用）
        [[nodiscard]] QRegion lastPaintRegionForTesting() const noexcept;

        /// 累计铺过多少次窗口底色：不透明底图铺满视口时不该再铺（只给用例用）
        [[nodiscard]] int backgroundFillCountForTesting() const noexcept;

        /// 全屏选框层的边框覆盖层此刻是否显形（只给用例用）
        [[nodiscard]] bool stageBorderOverlayVisibleForTesting() const noexcept;

        /// 边框覆盖层此刻画的选框，全局逻辑坐标（只给用例用）
        [[nodiscard]] QRect stageBorderSelectionForTesting() const;

        /// 全屏层边框覆盖层指针；非全屏层为 nullptr（只给用例用）
        [[nodiscard]] QWidget *stageBorderOverlayForTesting() const noexcept;

        /// 原生分层边框窗的原生句柄；没有原生窗或未进入全屏层时为 0（只给用例用）
        [[nodiscard]] quintptr stageBorderWindowHandleForTesting() const noexcept;

        /// 原生分层边框窗此刻是否显形（只给用例用）
        [[nodiscard]] bool stageBorderWindowVisibleForTesting() const noexcept;

        /// 压暗层此刻用的选框，全局逻辑坐标（只给用例用）
        [[nodiscard]] QRect stageDimSelectionForTesting() const;

    private:
        /**
         * @brief 文字的行内输入框：按下处在首行基线上摆一个多行的
         * @param canvasPoint 画布逻辑坐标，文字首行基线落在这条线上；输入框上沿按 ascent 往上退
         * @param initial 输入框的初始内容；新画的那条传空串
         * @param reEditing true 表示改的是已放下的那一条（提交走 setTextOfSelection），false 是新画一条
         * @note 框只在 \n 处断行（不软换行）：屏上看到的断行就是成品里的断行
         */
        void openTextEditor(const QPoint &canvasPoint, const QString &initial, bool reEditing);

        /**
         * @brief 提交输入框里的内容并收起输入框
         * @details 重编走 setTextOfSelection（进撤销栈，界面不碰图形本体），新画一条走
         *          setPendingText + 收笔；尾巴上的空行在提交前削掉，不留在图形里当空白行
         */
        void commitTextEditor();

        /**
         * @brief 收起输入框但不提交：Esc 取消这一条时用
         * @details 重编那一格原内容一个字没动，直接收起；新画那一格还要把在途图形喂给引擎
         *          收掉（空文本会被判退化而丢弃，正是「取消成功」的样子）
         */
        void cancelTextEditor();

        /// 收起输入框：销毁补刀与清成员只此一处，免得两条收场路各漏一半
        void closeTextEditor();

        /// 换工具时丢掉旧工具的在途手势：不提交旧图形，也不把旧起点喂给新工具
        void abandonStrokeForToolSwitch();

        /**
         * @brief 全屏选框层里选框落定：从冻屏裁出新画布换给引擎
         * @details 用 rebaseCanvas：尺寸不变，图形与撤销/重做历史随新原点平移，屏幕上仍压在原内容处；
         *          裁失败只记日志，选框停在这一处，不回退也不动窗口
         */
        void commitStageSelectionMove();

        /**
         * @brief 全屏选框层里缩放落定：从冻屏裁出新画布，再把图形画布坐标反向平移
         * @details 新画布原点相对旧画布挪了多少，图形坐标就反向挪多少，屏幕位置因此不变；
         *          撤销按 recropCanvas 的现有语义清空。
         */
        void commitStageSelectionResize();

        /**
         * @brief 画布在控件里的矩形
         * @return 小窗模式就是显示区；全屏层里按画布原点算，缩放期间原点停在起始选框上
         * @details 图形的手柄与绘制都用这一份：缩放时选框在变、画布原点不动，图形才钉在屏幕上。
         */
        [[nodiscard]] QRect canvasDisplayRect() const;

        /**
         * @brief 按内容行数调输入框的高度
         * @details 敲一行回车框就长一行，封顶在显示区高度之内——再多就盖住底图，
         *          看不见自己在给哪块写字（超出部分靠光标自带滚动）
         */
        void resizeTextEditorToContent();

        /// 当前显示区，绘制与坐标换算共用同一个算法
        [[nodiscard]] QRect currentDisplayRect() const;

        /**
         * @brief 压暗与圆角预览用的显示区
         * @details 全屏层拖动时这一份按每个鼠标事件即时更新，边框覆盖层与压暗边同拍；
         *          图形画布仍走 currentDisplayRect/canvasDisplayRect 的 16ms 节拍。
         */
        [[nodiscard]] QRect stageDimDisplayRect() const;

        /**
         * @brief 旋转手柄在控件坐标里的落点
         * @param frame 引擎给的八枚手柄点（画布逻辑坐标）
         * @param displayRect 画布在控件里的落点：与这次绘制/命中所用的坐标系必须是同一个
         * @return 控件内的点：上边中点往外挪一个固定偏移；那个位置出画布时翻到下边
         * @details 翻边是因为贴着上边缘的图形，柄按常规摆法会落到窗口外面，根本点不着。
         */
        [[nodiscard]] QPointF rotateHandlePointWidget(const std::array<QPointF, 8> &frame, const QRect &displayRect) const;

        /**
         * @brief 这个控件坐标点抓住了哪枚手柄
         * @param widgetPoint 控件内坐标
         * @return 抓住的手柄；没抓住任何一枚时返回 None
         * @details 在控件坐标里按距离判：容差是「手指能命中的距离」，不该随画布缩放变粗变细。
         */
        [[nodiscard]] Core::SelectionHandle handleAt(const QPoint &widgetPoint) const;

        Core::IAnnotationEngine &m_engine;           ///< 标注引擎，不拥有
        bool                     m_stroking = false; ///< 正在画一条新图形

        bool       m_ignoreNextRelease = false; ///< 双击收笔之后吞掉那一次松手
        bool       m_dragging          = false; ///< 正在拖动选中项
        bool       m_handleDragging    = false; ///< 正在拖选中框上的手柄（缩放或旋转）
        bool       m_awaitingText      = false; ///< 文字在途：这条图形由输入框提交，而不是由抬笔提交
        bool       m_reEditingText     = false; ///< 输入框此刻改的是已放下的那一条，而不是新画的一条
        QPoint     m_lastCanvasPoint;           ///< 上一次事件换算到的画布坐标
        QTextEdit *m_textEditor = nullptr;      ///< 行内输入框（多行），用完即销毁

        /**
         * @brief 画屏幕边框与选择档抓点
         * @param painter 画笔
         * @param canvasRect 画布在控件里的矩形；提示线只画它露在视口里的那几条边
         * @details 抓点沿画布边界摆，是否显形看 m_canvasGripsVisible（悬停时由 refreshCanvasGripHover 重算），
         *          本地裁剪拖动期间改摆到窗口边缘。
         */
        void paintCaptureFrame(QPainter &painter, const QRect &canvasRect);

        /// 全屏层底图：窗口色、冻屏、压暗、引擎图形与圆角预览；不含截取边框/抓点/放大镜
        void paintStageBase(QPainter &painter);

        /**
         * @brief 画引擎图形、选框与圆角预览：视图与全屏覆盖层共用这一份
         * @param painter 画笔
         * @param canvasRect 画布原点在控件里的矩形
         * @param dimRect 压暗之外的那块矩形（全屏层跟手选框）
         */
        void paintEngineContent(QPainter &painter, const QRect &canvasRect, const QRect &dimRect);

        /// 边框覆盖层要在自己的脏区里先补底图，再画新边框
        friend class StageBorderOverlay;

        /// 画布此刻是否整块落在视口里：只有这种时候才允许本地裁剪
        [[nodiscard]] bool canvasFullyVisible() const;

        /// 按此刻的光标位置重算裁剪抓点该不该显形；状态变了才重绘，逐帧移动不重画
        void refreshCanvasGripHover();

        /**
         * @brief 记下这一帧该落到的平移偏移，按显示节拍应用
         * @param offset 这一帧的目标偏移，逻辑像素
         * @details 与本地裁剪共用同一个节拍：第一次立即生效，之后一根节拍内只取最后一帧。
         */
        void requestPanOffset(const QPoint &offset);

        /// 应用待落的那一帧偏移并重绘；没有待落帧时什么都不做
        void applyPendingPanOffset();

        /// 松手时把最后一帧冲刷掉：不能让画布停在节拍之间
        void flushPendingPanOffset();

        /// 记下这一帧选框拖动/缩放的全局坐标，按显示节拍应用：第一次立即生效，之后只取最后一帧
        void requestStageSelectionDrag(const QPoint &globalPoint);

        /// 应用待落的那一帧选框拖动；没有待落帧时什么都不做
        void applyPendingStageSelectionDrag();

        /// 松手时把最后一帧冲刷掉并停表：选框要停在光标抬起的位置
        void flushPendingStageSelectionDrag(const QPoint &finalGlobal);

        /// 把选框按给定全局坐标挪/缩到该到的位置；选框没变化时返回 false
        bool applyStageSelectionDrag(const QPoint &globalPoint);

        /**
         * @brief 按给定全局坐标算选框这一帧该到的矩形，不改任何状态
         * @param globalPoint 指针此刻的全局坐标
         * @return 目标选框（全局逻辑坐标）；没超过手抖阈值时就是当前选框
         * @details 覆盖层用它即时跟手，节拍合并在同一个答案上落帧，两边不会算出两个矩形。
         */
        [[nodiscard]] QRect stageSelectionDragTarget(const QPoint &globalPoint) const;

        /// 把覆盖层对齐到最新压暗选框，避免节拍之间退回已落帧的旧位置
        void syncStageBorderOverlay();

        /**
         * @brief 把覆盖层对齐到给定选框，用于节拍之间即时跟手
         * @details 这里是原生边框窗的唯一入口：setSelection 成功就让子控件退场，失败就收掉
         *          原生窗、回退到子控件；回退只记一条 warning，本轮全屏层不再重试。
         */
        void syncStageBorderOverlay(const QRect &globalSelection);

        /// 原生边框窗不可用/上屏失败时记一条 warning；一轮全屏层只记一次
        void warnStageBorderFallback();

#ifdef Q_OS_WIN
        /**
         * @brief 按本轮冻屏建 GPU 阶段窗并交第一帧；失败就留在 Qt 阶段路径
         * @details 只在 setFrozenStage 里试一次：参数非法、设备创建失败或首帧上传失败都直接回退，
         *          不让用户在两条路径之间反复跳。GPU 窗由本视图持有，析构/退出全屏层时一起收掉。
         */
        void prepareGpuStage();

        /**
         * @brief 把当前冻屏、压暗选框与标注纹理交给 GPU 窗
         * @param globalSelection 这一帧要画的选框，全局逻辑坐标
         * @param rebuildAnnotations true 时重建标注纹理；拖动途中只换几何的帧传 false
         * @return 这一帧确实 Present 出去返回 true；没接管或上传失败返回 false
         * @details 只递窗口局部坐标：GPU 窗就贴在捕获屏原点上，全局坐标减屏幕原点即为窗口内坐标。
         *          标注纹理按画布逻辑尺寸建、以 canvasOrigin 落位：拖动选框只换原点不重建，
         *          缩放选框时原点钉在起始画布上，图形才不会跟着边框滑。
         *          上传失败会让本轮回退到 Qt 路径；已经回退时什么都不做。
         */
        [[nodiscard]] bool refreshGpuStageFrame(const QRect &globalSelection, bool rebuildAnnotations);

        /// 重建标注纹理：画布大小的透明 ARGB32 图，只画引擎内容；每次换新图让 GPU 重传
        void rebuildGpuAnnotations();

        /// 只重画标注纹理上的 engineRect（画布逻辑坐标）并记下物理脏矩形；空矩形表示整张重画
        void repaintGpuAnnotations(const QRect &engineRect);

        /// 把合帧留下的最后一处笔迹移动落到引擎与 GPU 上；没有待处理移动时什么都不做
        void applyPendingGpuStrokeMove();

        /// 收掉 GPU 阶段窗并回退到 Qt 阶段路径；一轮全屏层只记一条 warning
        void failGpuStage();
#endif

        /// 停掉只由拖拽/笔迹合帧驱动的节拍：还有别的待落帧或笔迹在途就继续走
        void stopDragUpdateTimerIfIdle();

        /// 在途笔迹被收笔/取消/续折点改写后补局部重绘；若 canvasChanged 已经整建过就不重复
        void refreshGpuPendingStrokePreview(const QRect &previousPreview, quint64 revisionBefore);

        /**
         * @brief 本地裁剪放大镜这一刻的几何
         * @details 像素插图、读数条与取样范围出自同一次布局：画与判据各算一遍就会「看着在框里、实际缺一块」。
         */
        struct CropMagnifierGeometry
        {
            QRect view;           ///< 像素插图，控件坐标；视野档为 off 时为空
            QRect readout;        ///< 读数条，控件坐标
            QRect source;         ///< 取样范围，全局坐标
            int   sampleEdge = 0; ///< 取样边长，逻辑像素
            int   cellSize   = 1; ///< 一格在插图里的边长
        };

        /// 算本地裁剪放大镜的几何；没在拖抓点时三个矩形都为空
        [[nodiscard]] CropMagnifierGeometry cropMagnifierGeometry() const;

        /// 读数条上的文字：当前范围尺寸与光标全局坐标
        [[nodiscard]] QString cropReadoutText() const;

        /// 画本地裁剪放大镜与读数条
        void paintCropMagnifier(QPainter &painter);

        /**
         * @brief 记下这一帧该落到的本地裁剪几何，按显示节拍应用
         * @param geometry 这一帧算出的新窗口矩形（全局逻辑坐标）
         * @details 每拍 setGeometry 窗口并更新平移偏移；第一次立即生效，之后按 16ms 一拍只取最后一帧。
         */
        void requestCropGeometry(const QRect &geometry);

        /// 应用待落的那一帧裁剪几何；没有待落帧时什么都不做
        void applyPendingCropGeometry();

        /// 松手时把最后一帧冲刷掉并停表：不能让窗口停在节拍之间
        void flushPendingCropGeometry();

        /// 提交本地裁剪：换画布、摆窗口、发 canvasCropped；失败时退回原几何
        void commitLocalCrop();

        bool                m_localCropping = false;                       ///< 「选择」档正在从画布边界本地裁剪
        Core::SelectionGrip m_localCropGrip = Core::SelectionGrip::None;   ///< 拖的是哪一条边或哪一个角
        QPoint              m_localCropStartGlobal;                        ///< 按下时的全局坐标
        QRect               m_localCropOriginalGeometry;                   ///< 按下前的窗口几何（等于画布矩形）
        QRect               m_localCropCurrentGeometry;                    ///< 这一趟裁剪当前落到的窗口矩形
        bool                m_windowMovePending = false;                   ///< 图内空白按住、还没超过手抖阈值
        bool                m_windowMoving      = false;                   ///< 正在整体挪窗口
        QPoint              m_windowMoveStartGlobal;                       ///< 整体挪窗按下时的全局坐标
        QPoint              m_mousePointWidget;                            ///< 抓点与放大镜用的最近指针位置，控件坐标；离开视图时挪到抓点容差外，表示不在视图内
        bool                m_pointerInside      = false;                  ///< 指针是否进过视图：没进来过就不摆抓点，免得开窗时按默认的 (0,0) 误判
        bool                m_canvasGripsVisible = false;                  ///< 裁剪抓点此刻是否显形：绘制只读这一份，不再按光标现算
        Core::MagnifierView m_magnifierView = Core::MagnifierView::Narrow; ///< 这一轮的放大镜视野档
        QTimer              m_dragUpdateTimer;                             ///< 拖动节拍：16ms 一拍，松手即停
        QRect               m_pendingCropGeometry;                         ///< 待落的那一帧裁剪几何
        bool                m_hasPendingCropGeometry = false;              ///< 有没有一帧裁剪还没落
        QPoint              m_pendingStageSelectionDrag;                   ///< 待落的那一帧选框拖动全局坐标
        bool                m_hasPendingStageSelectionDrag = false;        ///< 有没有一帧选框拖动还没落

        bool                m_spacePanActive      = false;       ///< 空格此刻按着：左拖改成平移画布
        bool                m_panDragging         = false;       ///< 中键或空格加左键正拖着画布
        bool                m_panDragMoved        = false;       ///< 这一趟拖动已经超过手抖阈值
        Qt::MouseButton     m_panButton           = Qt::NoButton; ///< 这一趟平移按的是哪个键
        QPoint              m_panDragStartGlobal;                ///< 平移按下时的全局坐标
        QPoint              m_panDragStartOffset;                ///< 平移按下前的偏移
        QPoint              m_panOffset;                         ///< 画布往左上方滚出的距离，逻辑像素
        QSize               m_panCanvasSize;                     ///< 上一张画布的尺寸：换了尺寸就把偏移清零
        QPoint              m_pendingPanOffset;                  ///< 待落的那一帧平移偏移
        bool                m_hasPendingPanOffset = false;       ///< 有没有一帧偏移还没落
        int                 m_widthWheelRemainder = 0;           ///< 滚轮调线宽攒下、还不足一格的 angleDelta 余量

        bool    m_frozenStageActive = false; ///< 全屏静止选框层是否启用
        QImage  m_frozenImage;               ///< 整屏冻帧，屏幕坐标上的静态背景
        QSize   m_frozenLogicalSize;         ///< 整屏逻辑尺寸
        int     m_captureCornerRadius = 0;   ///< 预览圆角半径，逻辑像素；0 表示不画
        QRect   m_stageSelection;            ///< 选框，全局逻辑坐标
        QRect   m_stageDimSelection;         ///< 压暗与圆角预览用的选框：拖动时逐事件跟手，图形仍按节拍
        QPoint  m_stageScreenOrigin;         ///< 捕获屏原点，全局逻辑坐标
        QPoint  m_stageCanvasOrigin;         ///< 画布原点的屏幕坐标：拖动/缩放期间停在起始选框，提交后跟到新选框
        qreal   m_frozenDevicePixelRatio = 1.0; ///< 冻屏的缩放因子：裁新画布时按它换算物理像素
        QString m_frozenScreenName;          ///< 冻屏所属屏幕，裁出来的画布继承这一格
        bool    m_stageMovingSelection = false; ///< 全屏层里正按着选框拖动
        bool    m_stageMoveMoved       = false; ///< 这一趟拖动已经超过手抖阈值
        QPoint  m_stageMoveStartGlobal;         ///< 选框拖动按下时的全局坐标
        QRect   m_stageMoveStartSelection;      ///< 按下前的选框，全局逻辑坐标
        bool                 m_stageResizingSelection = false;                 ///< 全屏层里正拖着选框边框
        Core::SelectionGrip  m_stageResizeGrip         = Core::SelectionGrip::None; ///< 拖的是哪条边或哪个角
        QPoint               m_stageResizeStartGlobal;                         ///< 缩放按下时的全局坐标
        QRect                m_stageResizeStartSelection;                      ///< 缩放按下前的选框
        QRegion             m_lastPaintRegion;           ///< 最后一次绘制事件收到的区域，供用例读
        int                 m_backgroundFillCount = 0;   ///< 铺过窗口底色的累计次数，供用例判「这一层有没有被省掉」
        bool                m_firstFramePainted = false; ///< 首帧是否已经报出去
        bool                m_gpuStageActive    = false; ///< 原生 GPU 层是否接管阶段底（本视图只铺 alpha 1）
        StageBorderOverlay *m_stageBorderOverlay = nullptr; ///< 全屏层即时跟手的边框覆盖层，视图的子控件
        std::unique_ptr<StageBorderWindow> m_stageBorderWindow; ///< 全屏层的原生分层边框窗；属主没了它就没了
        bool m_stageBorderFallbackWarned = false; ///< 本轮是否已因原生边框窗失败记过 warning
        bool m_gpuStageFailureForTesting = false; ///< 用例强制本轮全屏层走 Qt 路径，不试 GPU
#ifdef Q_OS_WIN
        std::unique_ptr<StageGpuPresenter> m_gpuStagePresenter; ///< 全屏阶段底的 GPU 窗；不接管时为空
        QImage      m_gpuAnnotations;                           ///< 标注纹理：画布大小的透明底，只画引擎内容
        bool        m_gpuAnnotationsDirty = true;               ///< 引擎/倍比变了，下一帧重建标注纹理
        bool        m_gpuStageWarned      = false;              ///< 本轮是否已因 GPU 层失败记过 warning
        std::size_t m_gpuAnnotationsBuildCount = 0;             ///< 标注纹理重建次数，供重建节流用例核对
        quint64     m_gpuAnnotationsRevision = 0;               ///< 标注纹理版本：每次内容变了递增，0 表示还没建过
        QRect       m_gpuAnnotationsPendingDirtyPixels;         ///< 还没交给 GPU 的改动并集；空表示没有待传改动
        bool        m_hasPendingStrokeMove = false;             ///< 笔迹移动已到但还没到合帧节拍
        QPoint      m_pendingStrokePoint;                       ///< 合帧保留的最后一处笔迹位置（画布逻辑坐标）
        QRect       m_gpuPreviewPaintedBounds;                  ///< 常驻纹理里此刻画着的在途预览范围（画布逻辑坐标）；空表示没有
        std::size_t m_gpuAnnotationsPartialRepaintCount = 0;    ///< 局部重绘累计次数，供用例核对没再整张建图
        quint64     m_gpuAnnotationsRepaintedPixels = 0;        ///< 局部重绘累计像素数，供用例核对只画脏区
#endif
    };

} // namespace GyanisScribe::Gui
