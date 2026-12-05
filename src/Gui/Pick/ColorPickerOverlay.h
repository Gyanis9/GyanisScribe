/**
 * @file ColorPickerOverlay.h
 * @brief 取色遮罩：全屏冻帧、放大镜跟光标、点一下就复制颜色
 * @author Gyanis
 * @date 2026-10-10
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include "Base/Types.h"
#include "Core/Pick/ColorFormat.h"
#include "Core/Pick/PickGeometry.h"
#include "Gui/Theme/DesignTokens.h"

#include <QColor>
#include <QPoint>
#include <QRegion>
#include <QWidget>

#include <vector>

namespace GyanisScribe::Gui
{

    /**
     * @brief 取色遮罩
     * @details 显示的是按下热键那一刻抓的那一帧，不是实时画面：放大镜要看的正是当前帧，
     *          实时抓屏会让鼠标一停画面就变，颜色抄不准。
     *          左键点 = 取这个颜色并关闭，Esc = 不取直接关闭。
     */
    class ColorPickerOverlay : public QWidget
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造遮罩
         * @param frame 这一屏的冻帧
         * @param screenGeometry frame 对应屏幕的几何，屏幕坐标
         * @param format 复制用的颜色写法
         * @param casing HEX 字母那几位的大小写（写法不是 HEX 时不起作用）
         * @param view 放大镜视野档；「不显示」只收掉那枚像素插图，当前像素的十字与信息条照旧
         * @param palette 主题色板，放大镜边框与文字色取它；只收一档色板而不收主题管理器，
         *                是因为取色对话框也要开这层遮罩，而对话框手里没有 ThemeManager
         * @param parent Qt 父对象
         */
        ColorPickerOverlay(Base::CapturedImage frame, const QRect &screenGeometry, Core::ColorFormat format, Core::HexCasing casing, Core::MagnifierView view,
                           const ThemePalette &palette, QWidget *parent = nullptr);

        /**
         * @brief 某一屏幕坐标处的颜色
         * @param globalPos 屏幕坐标
         * @return 该像素的颜色；坐标落在冻帧之外时夹到边缘取色
         */
        [[nodiscard]] QColor colorAt(const QPoint &globalPos) const;

        /**
         * @brief 当前光标的屏幕坐标
         * @return 遮罩内最后一次移动到的位置，初始为构造时的光标位置
         * @note 不叫 cursor()：那会和 QWidget::cursor() 同名，经基类指针一调拿到的是另一个东西
         */
        [[nodiscard]] QPoint pointerPosition() const;

        /**
         * @brief 当前颜色按当前写法排好的文本
         * @return 与 colorPicked 里那条文本同源
         */
        [[nodiscard]] QString currentText() const;

        /**
         * @brief 这一轮会不会画出那枚像素插图
         * @return 视野档不是「不显示」时为真
         * @details 判据要有出口：画在遮罩里的东西没法从外面看，而「设置里选了不显示却没接上」
         *          正是只能靠这一类核对才发现的错。
         */
        [[nodiscard]] bool isMagnifierVisible() const noexcept;

        /**
         * @brief 记下弹出这一刻哪些鼠标键还按着
         * @details 正式路径由 showEvent() 用 QGuiApplication::mouseButtons() 填进来；这一笔开成公开方法，
         *          是因为「按着键弹出」这个状态造不出来（合成事件改不动 QGuiApplication::mouseButtons），
         *          用例只能把这一笔直接递进去。传 Qt::NoButton 就是普通的、无按键弹出。
         * @param down 弹出那一刻仍按着的键
         */
        void noteHeldButtons(Qt::MouseButtons down);

        /**
         * @brief 交给遮罩的「最近取色」清单
         * @param colors 颜色列表，最近的在前；空表不摆色块行
         * @details 摆在屏幕底边中间：点一下就是取那个颜色（按当前写法复制并关闭），
         *          数字键 1..8 取第几个。同样的颜色重复取工作时不必回原处重新对像素
         */
        void setRecentColors(std::vector<QColor> colors);

        /**
         * @brief 上一次请求重绘的范围
         * @return 窗口逻辑坐标下的区域
         * @details 遮罩底下是一张不会变的冻帧，鼠标每动一下重铺整屏在 4K 上是 33MB 的写。
         *          改成只刷读数那几块之后，「旧位置的放大镜有没有一起刷掉」在外面看不见，
         *          只能靠核对请求出去的区域。
         */
        [[nodiscard]] QRegion lastRepaintRegionForTesting() const;

    signals:
        /**
         * @brief 用户取定了一个颜色
         * @param color 颜色本体
         * @param text 按当前写法排好的文本，直接可粘进 CSS 或编辑器
         */
        void colorPicked(const QColor &color, const QString &text);

        /// 用户按 Esc 放弃取色
        void cancelled();

    protected:
        /**
         * @brief 画遮罩：冻帧、压暗层、放大镜与底部色块行
         * @details 重写 QWidget::paintEvent()：抓来的冻帧按逻辑尺寸铺满整窗（高 DPI 下帧比逻辑
         *          尺寸大，不缩就会画出屏幕外），再压一层半透明黑，最后按光标位置画放大镜与色块行。
         *          帧还没到手时什么都不画，窗口留成默认底色。
         * @param event 绘制事件，本实现不读它
         */
        void paintEvent(QPaintEvent *event) override;

        /**
         * @brief 记下弹出那一刻左键是否还按着
         * @details 重写 QWidget::showEvent()：热键与托盘菜单多半是鼠标点出来的，遮罩弹出时那一按常常还没松。
         *          不记这一笔，同一按的尾巴落到这一层上就会被当成一次真的取色，用户还没看清放大镜读数颜色就没了。
         * @param event 显示事件，本实现不读它
         */
        void showEvent(QShowEvent *event) override;

        /**
         * @brief 那一按松开时解除吸收
         * @details 重写 QWidget::mouseReleaseEvent()：松手说明原来那一按已经结束，之后的点击都是用户看清之后自己点的。
         * @param event 鼠标松开事件
         */
        void mouseReleaseEvent(QMouseEvent *event) override;

        /**
         * @brief 记下光标位置并重绘
         * @details 重写 QWidget::mouseMoveEvent()：光标取全局坐标（放大镜与色块命中都按全局算），
         *          顺带算出这一格是否压在色块行上，然后请求重绘；不改可见性，也不动窗口几何。
         * @param event 鼠标移动事件
         */
        void mouseMoveEvent(QMouseEvent *event) override;

        /**
         * @brief 左键取色，右键等同 Esc
         * @details 重写 QWidget::mousePressEvent()：压在色块行上就取那一块（色块行是给「再取一次
         *          最近用过的色」留的），没压住就按光标取底下的像素，两条出口都随即收窗。右键不发
         *          颜色，只发 cancelled()——取色中途最想做的就是把这一层关掉。
         * @param event 鼠标按下事件
         */
        void mousePressEvent(QMouseEvent *event) override;

        /**
         * @brief 认 Esc 与数字键 1..8，其余交回 Qt
         * @details 重写 QWidget::keyPressEvent()：Esc 作废这一轮；不带修饰键的 1..8 取色块行上
         *          对应那一块，与点击取那一块共用一条出口，光标动没动都不影响；色块行没那么长时
         *          这个键不作处理，继续交回基类，输入法与系统组合键因此仍归它们自己。
         * @param event 键盘按下事件
         */
        void keyPressEvent(QKeyEvent *event) override;

    private:
        /// 取当前色并发信号、随后关闭遮罩
        void pickAndClose();

        /// 取定一个颜色：发信号、随后关闭遮罩；色块行与光标取色共用这一处出口
        void deliverColor(const QColor &color);

        /// 某个屏幕坐标压在色块行的第几块上；不在任何一块上时返回 -1
        [[nodiscard]] int swatchIndexAt(const QPoint &globalPos) const;

        /**
         * @brief 光标在某一处时，放大镜与信息条共占的窗口矩形
         * @param cursor 光标位置，屏幕坐标
         * @return 窗口逻辑坐标下的矩形；描边压在矩形边界上，按线宽往外让出那一圈
         */
        [[nodiscard]] QRect readoutRectAt(const QPoint &cursor) const;

        /**
         * @brief 一次移动要重绘的区域
         * @param previousCursor 移动前的光标，屏幕坐标
         * @return 旧位置与新位置的读数、两处十字线、色块行的并集，窗口逻辑坐标
         * @details 冻帧不会变，需要重画的只有跟着光标动的那几块；漏掉旧位置就会在冻帧上留一圈擦不掉的放大镜。
         */
        [[nodiscard]] QRegion cursorDirtyRegion(const QPoint &previousCursor) const;

        /// 记下这一趟要刷的区域再请求重绘：区与请求必须成对，判据核对的正是这一笔
        void requestRepaint(const QRegion &region);

        Base::CapturedImage      m_frame;              ///< 这一屏的冻帧
        QRect                    m_screenGeometry;     ///< 冻帧对应屏幕的几何
        Core::ColorFormat        m_format;             ///< 复制用的写法
        Core::HexCasing          m_hexCasing;          ///< 写法是 HEX 时字母那几位的大小写
        Core::MagnifierView      m_magnifierView;      ///< 放大镜视野档，「不显示」时只画十字与信息条
        ThemePalette             m_palette;            ///< 主题色板，画放大镜边框用主色
        QPoint                   m_cursor;             ///< 当前光标的屏幕坐标
        std::vector<QColor>      m_recent;             ///< 最近取色清单，最近的在前；命中的下标与色块行同序
        int                      m_hoveredSwatch = -1; ///< 光标压在色块行第几块上；-1 表示没压在任何一块上
        bool m_absorbNextPress = false; ///< 弹出时左键还按着：下一次按下先吸收掉，别把热键那一按当成取色
        QRegion m_lastRepaintRegion;    ///< 上一次请求重绘的区域，供用例核对脏区没漏掉旧位置的读数
    };

} // namespace GyanisScribe::Gui
