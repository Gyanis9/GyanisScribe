/**
 * @file GlassFrame.h
 * @brief 截图预览的玻璃包裹层：模糊环境光、半透明玻璃边、高光与柔和投影
 * @author Gyanis
 * @date 2026-12-26
 * @version 0.1.0
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QColor>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QRect>
#include <QSize>
#include <QWidget>

#include <optional>

namespace GyanisScribe::Gui
{
    /**
     * @brief 玻璃包裹层的度量：外投影留白、四边玻璃带宽与外层圆角半径
     * @details 都按控件短边等比收缩；窄窗口下仍保证每边至少 4 像素的带宽。
     */
    struct GlassFrameMetrics
    {
        int   shadowMargin = 0; ///< 投影向外扩散的留白，逻辑像素
        int   band         = 0; ///< 图片四周玻璃带的宽度，逻辑像素
        qreal outerRadius  = 0.0; ///< 外框连续曲率圆角半径
    };

    /**
     * @brief 按控件短边计算玻璃包裹层度量
     * @param boundsSize 控件可用尺寸
     * @return 度量；尺寸为空时全为 0
     */
    [[nodiscard]] GlassFrameMetrics glassFrameMetrics(const QSize &boundsSize);

    /**
     * @brief 图片在玻璃框内的落位矩形（四边各留出投影与玻璃带）
     * @param bounds 控件矩形
     * @param imageSize 图片像素尺寸
     * @return 等比缩放后的图片矩形；图片为空或放不下时返回空矩形
     * @note 玻璃带宽与投影严格按玻璃框度量对称收缩，图片本身不裁切，
     *       识别结果窗的高亮框与预览控件都基于这一矩形换算。
     */
    [[nodiscard]] QRect glassImageRect(const QRect &bounds, const QSize &imageSize);

    /**
     * @brief 在给定矩形内画出整圈玻璃与图片
     * @param painter 目标画家
     * @param bounds 控件矩形
     * @param image 要显示的截图或标注成品
     * @param highlight 可选的叠加方框（控件坐标），画在图片上层
     * @param highlightColor 方框颜色；无效色时取当前主题主色
     * @details 四边玻璃带由同一路径围合：先画向外渐隐的投影，再以模糊后的截图作环境光、
     *          罩上主题底色的半透明层与顶部高光，最后描外沿并让图片完整落在玻璃孔内。
     *          颜色全部取自 paint 时的当前主题，浅色、深色与高对比度各用一套取值。
     */
    void paintGlassFrame(QPainter &painter, const QRect &bounds, const QImage &image, const std::optional<QRect> &highlight = std::nullopt,
                         const QColor &highlightColor = QColor{});

    /**
     * @brief 可自绘玻璃包裹层的图像控件
     * @details 按控件当前尺寸等比摆放图片并重画玻璃；设置图片或高亮时调用 update()。
     */
    class GlassFrameWidget : public QWidget
    {
    public:
        /**
         * @brief 构造一个空的玻璃预览控件
         * @param parent Qt 父对象
         */
        explicit GlassFrameWidget(QWidget *parent = nullptr);

        /**
         * @brief 设置要显示的图片
         * @param image 截图或标注成品；空图表示什么都不画
         */
        void setImage(const QImage &image);

        /**
         * @brief 设置叠加在图片上层的方框
         * @param highlight 控件坐标下的方框；std::nullopt 表示不画框
         * @param color 方框颜色；无效色时取当前主题主色
         */
        void setHighlight(const std::optional<QRect> &highlight, const QColor &color);

        /**
         * @brief 当前图片在控件内的落位矩形
         * @return 控件坐标下的图片矩形；空图时为空
         */
        [[nodiscard]] QRect imageRect() const;

    protected:
        /**
         * @brief 按当前尺寸重画玻璃包裹层与图片
         * @param event 重绘事件
         */
        void paintEvent(QPaintEvent *event) override;

    private:
        QImage               m_image;            ///< 当前显示的图片
        std::optional<QRect> m_highlight;        ///< 叠加方框，控件坐标
        QColor               m_highlightColor;   ///< 方框颜色，无效色时取主题主色
    };

    /**
     * @brief 以 QLabel 身份承载玻璃预览的标签
     * @details 美化分享与 Bug 报告按 QLabel 查找预览控件，公开接口也只保留设图一项；
     *          绘制完全由玻璃包裹层接管，不再依赖标签的 pixmap 缩放。
     */
    class GlassImagePreview : public QLabel
    {
    public:
        /**
         * @brief 构造一个空的玻璃预览标签
         * @param parent Qt 父对象
         */
        explicit GlassImagePreview(QWidget *parent = nullptr);

        /**
         * @brief 设置要显示的图片
         * @param image 要预览的成品图；空图表示什么都不画
         */
        void setImage(const QImage &image);

    protected:
        /**
         * @brief 按当前尺寸重画玻璃包裹层与图片
         * @param event 重绘事件
         */
        void paintEvent(QPaintEvent *event) override;

    private:
        QImage m_image; ///< 当前显示的图片
    };
} // namespace GyanisScribe::Gui
