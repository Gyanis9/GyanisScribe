/**
 * @file TestPickCoordinator.cpp
 * @brief 取色协调器的重入用例：遮罩已经在时再起一层只抬旧窗，不再抓帧叠窗
 */

#include "App/PickCoordinator.h"

#include "Base/Types.h"
#include "Core/Capture/IScreenCaptureSource.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Pick/ColorPickerOverlay.h"
#include "Gui/Theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QWidget>

#include <filesystem>
#include <memory>
#include <utility>

using GyanisScribe::App::PickCoordinator;
using GyanisScribe::Base::CapturedImage;
using GyanisScribe::Base::Error;
using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Base::Expected;
using GyanisScribe::Core::IScreenCaptureSource;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::ColorPickerOverlay;
using GyanisScribe::Gui::ThemeManager;

namespace
{
    std::unique_ptr<QApplication> application;

    /// 取色重入用例的最小抓帧替身：每抓一次记一笔，并交回一张 64x48 的纯色帧
    class FakeCapture final : public IScreenCaptureSource
    {
    public:
        [[nodiscard]] Expected<CapturedImage> grabScreen(const QString &screenName) const override
        {
            ++calls;
            lastScreenName = screenName;
            CapturedImage captured;
            captured.image = QImage{QSize(64, 48), QImage::Format_ARGB32_Premultiplied};
            captured.image.fill(QColor(12, 200, 34));
            captured.logicalSize      = QSize(64, 48);
            captured.devicePixelRatio = 1.0;
            captured.screenName       = screenName;
            captured.logicalRegion    = QRect(0, 0, 64, 48);
            captured.capturedAt       = QDateTime::currentDateTime();
            return captured;
        }

        [[nodiscard]] Expected<CapturedImage> grabWindow(quintptr) const override
        {
            return std::unexpected(Error{ErrorCode::PlatformUnsupported, "测试替身：不抓窗口"});
        }

        mutable int     calls = 0;
        mutable QString lastScreenName;
    };

    /// 顶层层里数得出来的取色遮罩个数：叠了几层一眼可见
    [[nodiscard]] int pickerCount()
    {
        int count = 0;
        for (QWidget *const widget: QApplication::topLevelWidgets())
        {
            if (qobject_cast<ColorPickerOverlay *>(widget) != nullptr)
            {
                ++count;
            }
        }
        return count;
    }

    class PickCoordinatorFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            qputenv("QT_QPA_PLATFORM", "offscreen");
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestAppPickCoordinator";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
            QCoreApplication::setOrganizationName(QStringLiteral("Gyanis"));
            QCoreApplication::setApplicationName(QStringLiteral("GyanisScribe-Tests"));
        }

        static void TearDownTestSuite()
        {
            for (QWidget *const widget: QApplication::topLevelWidgets())
            {
                widget->close();
            }
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            application.reset();
        }

        void SetUp() override
        {
            ASSERT_TRUE(m_temp.isValid());
            m_settings = std::make_unique<SettingsStore>(std::filesystem::path{m_temp.path().toStdWString()} / "settings.ini");
            m_theme    = std::make_unique<ThemeManager>(*m_settings);
        }

        void TearDown() override
        {
            for (QWidget *const widget: QApplication::topLevelWidgets())
            {
                widget->close();
            }
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            m_theme.reset();
            m_settings.reset();
        }

        QTemporaryDir                  m_temp;
        std::unique_ptr<SettingsStore> m_settings;
        std::unique_ptr<ThemeManager>  m_theme;
    };
} // namespace

/**
 * @brief 钉住取色遮罩已经在时再按热键/托盘入口，只把旧窗抬回前台，不再抓帧也不叠第二层
 * @details 旧实现每次都 new 一层无父的全屏遮罩并覆盖 QPointer：旧窗没人销毁，两层冻帧叠着要逐层关。
 */
TEST_F(PickCoordinatorFixture, StartWhileOverlayVisibleDoesNotStackASecondOverlay)
{
    FakeCapture capture;
    PickCoordinator coordinator{*m_settings, *m_theme, capture};

    coordinator.start();
    ASSERT_EQ(pickerCount(), 1) << "第一次 start() 应只摆出一层取色遮罩";
    ASSERT_EQ(capture.calls, 1);

    coordinator.start();
    EXPECT_EQ(pickerCount(), 1) << "遮罩还在时再 start() 不该再叠一层";
    EXPECT_EQ(capture.calls, 1) << "遮罩还在时不该再抓一帧";

    coordinator.start();
    EXPECT_EQ(pickerCount(), 1);
    EXPECT_EQ(capture.calls, 1);
}
