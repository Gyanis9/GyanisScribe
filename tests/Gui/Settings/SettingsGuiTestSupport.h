/**
 * @file SettingsGuiTestSupport.h
 * @brief 设置组件用例共用的唯一 QApplication 与进程主题入口
 * @note 同一可执行体内的多个用例文件都包含本头；inline 全局环境只注册一次。
 */

#pragma once

#include "Gui/Theme/DesignTokens.h"
#include "Gui/Theme/SquircleStyle.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCoreApplication>
#include <QPalette>
#include <QString>

#include <memory>

namespace SettingsGuiTestSupport
{
    inline std::unique_ptr<QApplication> application;

    class SettingsGuiEnvironment final : public ::testing::Environment
    {
    public:
        void SetUp() override
        {
            // 像素断言按逻辑像素取样，与现有控件测试一样排除桌面缩放差异。
            qputenv("QT_SCALE_FACTOR", "1");
            static int argumentCount = 1;
            static char argumentZero[] = "TestGuiSettings";
            static char *arguments[] = {argumentZero, nullptr};
            application = std::make_unique<QApplication>(argumentCount, arguments);
            GyanisScribe::Gui::SquircleStyle::install();
        }

        void TearDown() override
        {
            application.reset();
        }
    };

    [[maybe_unused]] inline ::testing::Environment *const environment = ::testing::AddGlobalTestEnvironment(new SettingsGuiEnvironment);

    /// 把主题挂到进程样式上；调用方负责在用例结束时恢复先前的样式、调色板与档位。
    inline void applyTheme(const GyanisScribe::Gui::ThemeKind kind)
    {
        using namespace GyanisScribe::Gui;
        setTextThemeKind(kind);
        qApp->setPalette(buildApplicationPalette(paletteFor(kind)));
        qApp->setStyleSheet(ThemeManager::styleSheetFor(kind));
    }

    /// 排空布局请求与投递事件，使几何在断言前稳定。
    inline void settle()
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QCoreApplication::processEvents();
    }
} // namespace SettingsGuiTestSupport