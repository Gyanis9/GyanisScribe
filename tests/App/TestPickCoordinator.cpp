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
#include <QPointer>
#include <QRect>
#include <QScreen>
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
            if (failNext)
            {
                failNext = false;
                return std::unexpected(Error{ErrorCode::ScreenUnavailable, "测试替身：这一屏此刻抓不下来"});
            }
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
        mutable bool    failNext = false;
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

    ASSERT_TRUE(coordinator.start().has_value());
    ASSERT_EQ(pickerCount(), 1) << "第一次 start() 应只摆出一层取色遮罩";
    ASSERT_EQ(capture.calls, 1);

    EXPECT_TRUE(coordinator.start().has_value());
    EXPECT_EQ(pickerCount(), 1) << "遮罩还在时再 start() 不该再叠一层";
    EXPECT_EQ(capture.calls, 1) << "遮罩还在时不该再抓一帧";

    EXPECT_TRUE(coordinator.start().has_value());
    EXPECT_EQ(pickerCount(), 1);
    EXPECT_EQ(capture.calls, 1);
}

/**
 * @brief 钉住上一张遮罩已关、还没轮到 deleteLater 时再取色要重建，不能只抬那张隐藏窗
 * @details close() 之后 QPointer 仍非空，旧实现看到它非空就直接 raise()+activateWindow()：
 *          隐藏窗抬不起来，用户按了取色什么也不会发生。判据按 isActive() 区分「还在屏幕上」与「只是对象还没销毁」。
 */
TEST_F(PickCoordinatorFixture, StartAfterCloseRebuildsInsteadOfRaisingAHiddenOverlay)
{
    FakeCapture capture;
    PickCoordinator coordinator{*m_settings, *m_theme, capture};

    ASSERT_TRUE(coordinator.start().has_value());
    ASSERT_EQ(pickerCount(), 1);
    ASSERT_EQ(capture.calls, 1);
    ASSERT_TRUE(coordinator.isActive());

    QPointer<ColorPickerOverlay> oldOverlay;
    for (auto *widget: QApplication::topLevelWidgets())
    {
        if (auto *picker = qobject_cast<ColorPickerOverlay *>(widget))
        {
            oldOverlay = picker;
        }
    }
    ASSERT_FALSE(oldOverlay.isNull());

    oldOverlay->close();
    EXPECT_FALSE(coordinator.isActive()) << "遮罩已经关掉（只剩 deleteLater 在队列里），isActive() 还报有";
    ASSERT_FALSE(oldOverlay.isNull()) << "前提：close() 只是排了 deleteLater，对象此刻还在";

    ASSERT_TRUE(coordinator.start().has_value());
    EXPECT_EQ(capture.calls, 2) << "上一张遮罩已关时再取色必须重抓一帧，而不是 raise 一张隐藏窗";
    QPointer<ColorPickerOverlay> fresh;
    for (auto *widget: QApplication::topLevelWidgets())
    {
        auto *picker = qobject_cast<ColorPickerOverlay *>(widget);
        if (picker != nullptr && picker != oldOverlay)
        {
            fresh = picker;
        }
    }
    ASSERT_FALSE(fresh.isNull()) << "旧遮罩还没销毁时再取色没有建新的一层";
    EXPECT_TRUE(fresh->isVisible());
    EXPECT_EQ(fresh->geometry().size(), QApplication::primaryScreen()->geometry().size());
    EXPECT_TRUE(coordinator.isActive());

    // 旧遮罩按排好的 deleteLater 收掉，桌上只剩新的一层
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_TRUE(oldOverlay.isNull());
    EXPECT_EQ(pickerCount(), 1);
}

/**
 * @brief 钉住抓屏失败会返回可展示的原因而不是成功：调用方不该在遮罩没开时进入事件循环，
 *        并保留给热键/托盘用户的气泡文案；之后同一协调器仍可正常开始
 */
TEST_F(PickCoordinatorFixture, GrabFailureReportsWhyNoOverlayOpened)
{
    FakeCapture capture;
    PickCoordinator coordinator{*m_settings, *m_theme, capture};
    QString message;
    QObject::connect(&coordinator, &PickCoordinator::messageForUser, &coordinator, [&](const QString &text, GyanisScribe::Gui::ToastKind) { message = text; });
    capture.failNext = true;

    const auto failed = coordinator.start();
    ASSERT_FALSE(failed.has_value());
    EXPECT_EQ(failed.error().code, ErrorCode::ScreenUnavailable);
    EXPECT_TRUE(message.contains(QString::fromUtf8(failed.error().message.c_str()))) << message.toStdString();
    EXPECT_NE(failed.error().message.find("测试替身：这一屏此刻抓不下来"), std::string::npos);
    EXPECT_EQ(pickerCount(), 0);
    EXPECT_FALSE(coordinator.isActive());
    EXPECT_EQ(capture.calls, 1);

    const auto started = coordinator.start();
    EXPECT_TRUE(started.has_value());
    EXPECT_EQ(pickerCount(), 1);
    EXPECT_EQ(capture.calls, 2);
    EXPECT_TRUE(coordinator.isActive());
}
