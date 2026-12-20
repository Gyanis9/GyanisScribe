/**
 * @file ColorDialog.h
 * @brief 取色对话框：色域、HSV/RGB 数值、十六进制、色板与屏幕取色
 * @author Gyanis
 * @date 2026-12-06
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <QColor>
#include <QDialog>
#include <QPointer>

#include <vector>

class QLabel;
class QLineEdit;
class QVBoxLayout;

namespace GyanisScribe::Core
{
    class ISettingsStore;
} // namespace GyanisScribe::Core

namespace GyanisScribe::Gui
{
    class Button;
    class ColorPickerOverlay;
    class ColorField;
    class ColorSwatchGrid;
    class LineEdit;
    class SpinBox;

    /**
     * @brief 取色对话框
     * @details 自绘色域加数值输入：QColorDialog 在无边框窗口里与主题对不上，色板也不认项目自己那份
     *          （Core::kAnnotationPalette）。这里色板那两个区内嵌在对话框里，点一格即刻生效；
     *          「加入色板」把当前色并进 kAnnotationPalette，屏幕取色复用 ColorPickerOverlay。
     *          模态由调用方 exec()，确定即 accept，取消与 Esc 即 reject。
     */
    class ColorDialog final : public QDialog
    {
        Q_OBJECT

    public:
        /**
         * @brief 构造对话框
         * @param settings 色板的读写去处
         * @param initial 打开时的颜色
         * @param parent Qt 父对象
         */
        explicit ColorDialog(Core::ISettingsStore &settings, const QColor &initial, QWidget *parent = nullptr);

        /**
         * @brief 确定时选定的颜色
         * @return 当前色；取消时调用方本来就不该读它
         */
        [[nodiscard]] QColor selectedColor() const;

    private:
        /// 铺界面
        void buildUi();

        /**
         * @brief 换一个颜色并同步所有控件
         * @param color 新颜色
         * @param hueHint 已知的色相；小于 0 时从 color 自己取，取不到就沿用上一次
         * @details 色相要单独留：纯白纯黑的 QColor::hue() 是 -1，直接回读会让色相条跳回红色。
         */
        void setColor(const QColor &color, int hueHint);

        /// 把 m_color 写进色域、六个数值框、十六进制框与两片色板
        void syncControls();

        /// 把当前色并进色板并落盘
        void addToPalette();

        /// 开屏幕取色遮罩；遮罩选定了就回填
        void pickFromScreen();

        /// 十六进制框里的文本
        [[nodiscard]] QString hexText() const;

        Core::ISettingsStore &m_settings;  ///< 色板读写
        std::vector<QColor>   m_palette;   ///< 常用色：配置里那份，没填就是内置那八格
        std::vector<QColor>   m_recent;    ///< 最近使用：配置里那份
        QColor                m_color;     ///< 当前色
        int                   m_hue = 0;   ///< 当前色相；无彩色时也留着上一次那个

        ColorField      *m_field     = nullptr; ///< 色域
        SpinBox         *m_hueSpin   = nullptr; ///< 色相 0..359
        SpinBox         *m_saturationSpin = nullptr; ///< 饱和度 0..255
        SpinBox         *m_valueSpin = nullptr; ///< 明度 0..255
        SpinBox         *m_redSpin   = nullptr; ///< 红 0..255
        SpinBox         *m_greenSpin = nullptr; ///< 绿 0..255
        SpinBox         *m_blueSpin  = nullptr; ///< 蓝 0..255
        LineEdit        *m_hexEdit   = nullptr; ///< 十六进制输入
        ColorSwatchGrid *m_paletteGrid = nullptr; ///< 常用色
        ColorSwatchGrid *m_recentGrid  = nullptr; ///< 最近使用
        Button          *m_addPaletteButton = nullptr; ///< 加入色板
        QPointer<ColorPickerOverlay> m_picker; ///< 屏幕取色遮罩；还开着时连点按钮只抬旧窗，不重抓一帧
    };

} // namespace GyanisScribe::Gui
