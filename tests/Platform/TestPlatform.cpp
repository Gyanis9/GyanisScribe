#include "Platform/AnimationSettings.h"
#include "Platform/IPlatformIntegration.h"
#include "Platform/UnsupportedHotkeyBackend.h"
#include "Platform/WindowGeometry.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QPushButton>
#include <QWindow>
#include <QWidget>

#include <gtest/gtest.h>

#include <Windows.h>

#include "Platform/Windows/Win32Autostart.h"
#include "Platform/Windows/Win32HotkeyMapping.h"
#include "Platform/Windows/WindowsIntegration.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <optional>
#include <thread>

using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Platform::autostartCommandLine;
using GyanisScribe::Platform::createPlatformIntegration;
using GyanisScribe::Platform::hotkeyRegistrationFlags;
using GyanisScribe::Platform::isAutostartDisabledByShell;
using GyanisScribe::Platform::isCaptureExclusionSupported;
using GyanisScribe::Platform::ScreenWindow;
using GyanisScribe::Platform::UnsupportedHotkeyBackend;

namespace
{
    /// 保证进程里有一份 QApplication：用例各自造成立条件，先建过的直接复用
    /// @details Qt 每进程只允许一份应用对象，本文件里有两条用例要用 GUI（枚举窗口、元素检测）：
    ///          堆一份带静态存储期的，谁先跑到谁把它建起来，谁也不用借别处的初始化
    void ensureApplication()
    {
        if (QCoreApplication::instance() != nullptr)
        {
            return;
        }
        static int                argumentCount  = 1;
        static char               argumentZero[] = "TestPlatform";
        static char              *arguments[]    = {argumentZero, nullptr};
        static const QApplication application{argumentCount, arguments};
        Q_UNUSED(application);
    }
} // namespace

namespace
{
    /// 只补齐必答项的平台替身：不演任何能力，也没重写带默认实现的那几格
    /// @details 用例要验的正是接口自带的默认实现（元素查询与清场），所以那几格必须保持原样不重写。
    class StubPlatformIntegration final : public GyanisScribe::Platform::IPlatformIntegration
    {
    public:
        /// 能力表：全为假
        [[nodiscard]] GyanisScribe::Platform::PlatformCapabilities capabilities() const noexcept override
        {
            return {};
        }

        /// 平台显示名：固定的替身名
        [[nodiscard]] QString displayName() const override
        {
            return QStringLiteral("默认实现替身");
        }

        /// 热键后端：替身不演这一项
        [[nodiscard]] std::unique_ptr<GyanisScribe::Platform::IHotkeyBackend> createHotkeyBackend() override
        {
            return nullptr;
        }

        /// 前台窗口：替身不演这一项
        [[nodiscard]] GyanisScribe::Base::Expected<GyanisScribe::Platform::ForegroundWindow> foregroundWindow() const override
        {
            return std::unexpected(GyanisScribe::Base::Error{ErrorCode::PlatformUnsupported, "替身不演取前台窗口这一项"});
        }

        /// 开机启动状态：替身不演这一项
        [[nodiscard]] GyanisScribe::Base::Expected<bool> autostartEnabled() const override
        {
            return std::unexpected(GyanisScribe::Base::Error{ErrorCode::PlatformUnsupported, "替身不演开机启动这一项"});
        }

        /// 开关开机启动：替身不演这一项
        [[nodiscard]] GyanisScribe::Base::Expected<void> setAutostart(bool enabled) override
        {
            static_cast<void>(enabled);
            return std::unexpected(GyanisScribe::Base::Error{ErrorCode::PlatformUnsupported, "替身不演开机启动这一项"});
        }

        /// 窗口候选：替身不演这一项
        [[nodiscard]] GyanisScribe::Base::Expected<std::vector<ScreenWindow>> screenWindows() const override
        {
            return std::unexpected(GyanisScribe::Base::Error{ErrorCode::PlatformUnsupported, "替身不演枚举窗口这一项"});
        }

        /// 元素矩形链：替身不演这一项
        [[nodiscard]] GyanisScribe::Base::Expected<std::vector<QRect>> elementChainAtPoint(const QPoint &globalLogicalPoint,
                                                                                           const std::vector<quintptr> &excludeWindowHandles) const override
        {
            static_cast<void>(globalLogicalPoint);
            static_cast<void>(excludeWindowHandles);
            return std::unexpected(GyanisScribe::Base::Error{ErrorCode::PlatformUnsupported, "替身不演界面元素这一项"});
        }
    };
} // namespace

/**
 * @brief 钉住两个元素查询方法的默认实现：平台没有这一能力时回绝，而不是交回一条空链冒充「光标下没东西」
 * @details 替身没有重写这两格，验的是接口本身。默认实现若改成返回空链/空 optional，调用方会把
 *          「这台平台做不到」读成「这里没有元素」，降级提示也就再不会出现。
 */
TEST(PlatformIntegration, DefaultElementQueriesRejectWithAReason)
{
    StubPlatformIntegration stub;
    const QPoint           point{10, 10};

    const auto chain = stub.uiElementChainAtPoint(point, {});
    ASSERT_FALSE(chain.has_value()) << "默认实现居然给出了元素链";
    EXPECT_EQ(chain.error().code, ErrorCode::PlatformUnsupported);
    EXPECT_FALSE(chain.error().message.empty()) << "回绝时不许给空原因";

    const auto described = stub.uiElementAtPoint(point, {});
    ASSERT_FALSE(described.has_value()) << "默认实现居然给出了元素描述";
    EXPECT_EQ(described.error().code, ErrorCode::PlatformUnsupported);
    EXPECT_FALSE(described.error().message.empty()) << "回绝时不许给空原因";
}

/**
 * @brief 钉住清场的默认实现：没覆写的平台一律回「不支持」，且不假装成功
 * @details 替身没有重写 setSceneCleared，验的是接口本身。默认实现若改成返回成功，
 *          入口会在一个根本没做清场的平台上收起自己，用户拍到的仍是满屏图标。
 */
TEST(PlatformIntegration, SceneCleanupIsUnsupportedByDefault)
{
    StubPlatformIntegration integration;

    const auto cleared = integration.setSceneCleared(true);
    ASSERT_FALSE(cleared.has_value()) << "默认实现居然报告清场成功";
    EXPECT_EQ(cleared.error().code, ErrorCode::PlatformUnsupported);
    EXPECT_NE(cleared.error().message.find("不支持"), std::string::npos) << "回绝时没写清「不支持」：实际是 " << cleared.error().message;

    // 恢复同样走默认实现：既然进不去，恢复也不该报成功
    const auto restored = integration.setSceneCleared(false);
    ASSERT_FALSE(restored.has_value()) << "默认实现居然报告恢复成功";
    EXPECT_EQ(restored.error().code, ErrorCode::PlatformUnsupported);
}

/**
 * @brief 钉住系统「显示动画」查询可用：读得出一个稳定值，不因查询失败而崩
 * @details 这一格的值随用户的系统设置与平台变化，用例不断言具体真假；钉的是调用可用、
 *          同一进程内前后一致——真值由 Application 装进全局动画开关，测试侧另有注入入口。
 */
TEST(AnimationSettings, QueryAnswersAStableValue)
{
    const bool first  = GyanisScribe::Platform::animationsEnabled();
    const bool second = GyanisScribe::Platform::animationsEnabled();
    EXPECT_EQ(first, second) << "同一进程里两次查询给出了不同的答案";
}

/**
 * @brief 钉住桩后端的拒绝契约：不支持就说「不支持」，不静默成功
 * @details 桩本身是平台中立的实现；这里验的是「能力位为假时后端确实回绝」，与具体平台无关。
 */
TEST(UnsupportedHotkeyBackend, RejectsEveryOperationWithActionableReason)
{
    UnsupportedHotkeyBackend backend;

    const auto registered = backend.registerHotkey(1, Qt::ControlModifier | Qt::AltModifier, Qt::Key_A);
    ASSERT_FALSE(registered.has_value()) << "桩后端把登记当成了成功，用户会以为热键已经生效";
    EXPECT_EQ(registered.error().code, ErrorCode::PlatformUnsupported);
    EXPECT_NE(registered.error().message.find("本平台没有全局热键能力"), std::string::npos) << "文案要写出原因与替代做法，实际是：" << registered.error().message;

    const auto unregistered = backend.unregisterHotkey(1);
    ASSERT_FALSE(unregistered.has_value()) << "从没登记过的东西不能报注销成功";
    EXPECT_EQ(unregistered.error().code, ErrorCode::PlatformUnsupported);

    backend.unregisterAll(); // 空实现，但不能抛也不能留下任何登记
}

/**
 * @brief 钉住能力表与后端行为同解
 * @details 判据是「表说没有 → 后端必须回绝」。表说有时本用例不主动登记：
 *          Windows 那份后端会真的占住用户机器上的组合键，实机触发留给验收那一轮逐条核对。
 */
TEST(PlatformIntegration, CapabilityTableMatchesProvidedBackend)
{
    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);
    EXPECT_FALSE(integration->displayName().isEmpty()) << "平台名为空时关于页与降级提示都没东西可显示";

    EXPECT_TRUE(integration->capabilities().globalHotkeys) << "Windows 上 RegisterHotKey 是给得出了，能力表不许写假";
}

/**
 * @brief 钉住「取前台窗口」的能力位与实际给果同解
 * @details 托盘菜单按这一位决定放不放「截取当前窗口」，位与行为分家时要么白少一项、要么放一条按了报错的项。
 *          Windows 上不锁死结果：有没有前台窗口取决于用户此刻点了什么，这里只钉「不许报 PlatformUnsupported」
 *          （那等于说这台机器做不出来，与能力位矛盾）。
 */
TEST(PlatformIntegration, WindowDiscoveryCapabilityMatchesTheOutcome)
{
    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);

    EXPECT_TRUE(integration->capabilities().windowDiscovery) << "Windows 上 GetForegroundWindow 是给得出了，能力表不许写假";
    const auto window = integration->foregroundWindow();
    if (!window)
    {
        EXPECT_NE(window.error().code, ErrorCode::PlatformUnsupported) << "能力位说有，这一句却回绝：实际是 " << window.error().message;
        EXPECT_FALSE(window.error().message.empty()) << "回绝时不许给空原因";
    } else
    {
        EXPECT_NE(window->handle, static_cast<quintptr>(0)) << "报成功却交了个空句柄";

        // 进程名取不到（锁屏、权限不足、焦点在桌面）时留空是正常收场；取到了就必须是
        // 可执行文件名而不是全路径：记忆库按它做来源筛选与排除清单
        const auto processName = window->processName;
        const bool emptyName   = processName.isEmpty();
        const bool bareExeName =
                processName.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive) && !processName.contains(QLatin1Char('\\')) && !processName.contains(QLatin1Char('/'));
        EXPECT_TRUE(emptyName || bareExeName) << "进程名要么为空，要么是不含路径的可执行文件名：实际是 " << processName.toStdString();
    }
}

/**
 * @brief 钉住「枚举窗口」的能力位与实际给果同解
 * @details 遮罩按这一位决定要不要给「悬停认出整扇窗口」。位与行为分家时，要么白少一项功能，
 *          要么放一条一按就报错的选项。
 */
TEST(PlatformIntegration, WindowEnumerationCapabilityMatchesTheOutcome)
{
    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);

    if (!integration->capabilities().windowEnumeration)
    {
        const auto windows = integration->screenWindows();
        ASSERT_FALSE(windows.has_value()) << "能力位说没有，却还是交出了一份候选";
        EXPECT_EQ(windows.error().code, ErrorCode::PlatformUnsupported);
        EXPECT_NE(QString::fromStdString(windows.error().message).indexOf(QStringLiteral("框")), -1) << "回绝时没指替代做法：实际是 " << windows.error().message;
        return;
    }

    const auto windows = integration->screenWindows();
    if (!windows)
    {
        EXPECT_NE(windows.error().code, ErrorCode::PlatformUnsupported) << "能力位说有，这一句却回绝：实际是 " << windows.error().message;
        return;
    }

    // 进程名那一格要真能填上：排除清单按它比对，整列都是空串时那一格清单等于白填
    // （桌面上一扇可见窗口都没有的机器上这条不算数：那是这一台机器没有现场，不是实现的问题）
    const bool anyNamed = std::ranges::any_of(*windows, [](const GyanisScribe::Platform::ScreenWindow &window) { return !window.processName.isEmpty(); });
    if (!windows->empty())
    {
        EXPECT_TRUE(anyNamed) << "列出来 " << windows->size() << " 扇窗，进程名一个都没填上：排除清单没法用";
    }
}

/**
 * @brief 端到端钉住「枚举出来的窗口位置与 Qt 自己那一份读数是同一个点」
 * @details 两条独立来源对表：Qt 平台后端算的 frameGeometry()，与本仓「EnumWindows + DWM 可见边界 +
 *          按像素尺寸配对」算出的逻辑全局矩形。任一边改了取整、配对或过滤，这条就红。
 *          窗口是不是真的进了候选不能靠运气：用例自己有界地等它出现（最多两秒），等不到才判红。
 * @note 本机缩放是 100%，这一条钉住的是「枚举、过滤、配对与 DWM 边界」这一串；
 *       非 1 的缩放因子由 WindowGeometry 那组手算用例钉，两边各管一段，别拿这条的绿当那段的证据
 */
TEST(PlatformIntegration, EnumeratedWindowSitsWhereQtPutsIt)
{
    ensureApplication();

    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);
    if (!integration->capabilities().windowEnumeration)
    {
        GTEST_SKIP() << "本平台列不出窗口：这一格是降级出口，降级文案由上一条钉住";
    }

    QWidget probe;
    probe.setWindowTitle(QStringLiteral("智录窗口枚举探针"));
    probe.resize(260, 180);
    probe.show();
    // 句柄要在原生窗口真的建出来之后才拿得到：winId() 会把它同步建出来，
    // 在那之前 windowHandle()->handle() 是 0，比对出来的永远是「这扇窗不在候选里」
    const auto handle = static_cast<quintptr>(probe.winId());
    ASSERT_NE(handle, static_cast<quintptr>(0)) << "原生窗口句柄没建出来";

    std::vector<ScreenWindow> listed;
    const auto                deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    do
    {
        QCoreApplication::processEvents();
        const auto windows = integration->screenWindows();
        ASSERT_TRUE(windows.has_value()) << windows.error().message;
        listed = *windows;
        if (std::ranges::find(listed, handle, &ScreenWindow::handle) != listed.end())
        {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
    } while (std::chrono::steady_clock::now() < deadline);

    const auto found = std::ranges::find(listed, handle, &ScreenWindow::handle);
    ASSERT_NE(found, listed.end()) << "探针窗口没出现在候选里：多半是可见性、工具窗或 DWM 隐藏那一串过滤挡掉的";

    // 互差一格之内，不是逐位相等：DWM 报的「可见边界」与 Qt 算的 frameGeometry 对边框的取整本来就差一格
    // （本机实测各边 ±1）。缩放或配对出错会是几十格，这条判据照样打得中
    const auto qtFrame = probe.frameGeometry();
    EXPECT_TRUE(found->logicalGlobal.adjusted(-1, -1, 1, 1).contains(qtFrame))
            << "枚举给的矩形包不住 Qt 那份：枚举 " << found->logicalGlobal.x() << ',' << found->logicalGlobal.y() << ' ' << found->logicalGlobal.width() << '×'
            << found->logicalGlobal.height() << "，Qt " << qtFrame.x() << ',' << qtFrame.y() << ' ' << qtFrame.width() << '×' << qtFrame.height();
    EXPECT_TRUE(qtFrame.adjusted(-1, -1, 1, 1).contains(found->logicalGlobal)) << "反过来也得分一结论：两条换算只改一边就是静默错位";
    EXPECT_EQ(found->title, probe.windowTitle()) << "标题是候选列表上唯一能认出窗口的东西";

    // 客户区是抓帧真正拿到的那一块：它必须比整窗小（差的是标题栏与边框），且与 Qt 自己那份客户区几何同系
    const auto qtClient = probe.geometry();
    ASSERT_FALSE(found->clientLogicalGlobal.isNull()) << "平台没给出客户区读数：窗口模式的光标高亮就只能继续不画";
    EXPECT_TRUE(found->clientLogicalGlobal.adjusted(-1, -1, 1, 1).contains(qtClient))
            << "客户区矩形包不住 Qt 那份：平台 " << found->clientLogicalGlobal.x() << ',' << found->clientLogicalGlobal.y() << ' ' << found->clientLogicalGlobal.width() << '×'
            << found->clientLogicalGlobal.height() << "，Qt " << qtClient.x() << ',' << qtClient.y() << ' ' << qtClient.width() << '×' << qtClient.height();
    EXPECT_TRUE(qtClient.adjusted(-1, -1, 1, 1).contains(found->clientLogicalGlobal)) << "互指要双向都成立，只补一套换算就是静默错位";
    EXPECT_LT(found->clientLogicalGlobal.height(), found->logicalGlobal.height()) << "客户区不比整窗矮，说明两份读数是同一个来源抄的，抓帧的原点会偏到标题栏上";
    EXPECT_GT(found->clientLogicalGlobal.height(), qtClient.height() - 2) << "客户区矮得离谱：多半把整窗矩形当成了客户区";
}

/**
 * @brief 钉住「界面元素」的能力位与实际给果同解
 * @details 遮罩按这一位决定悬停要不要细问元素。位与行为分家时要么白少一项、
 *          要么鼠标每动一格都去问一条注定拒绝的路。
 */
TEST(PlatformIntegration, UiElementCapabilityMatchesTheOutcome)
{
    ensureApplication();
    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);

    const auto chain = integration->elementChainAtPoint(QPoint{0, 0}, {});
    if (!integration->capabilities().uiElements)
    {
        ASSERT_FALSE(chain.has_value()) << "能力位说没有，却还是交出了一份元素链";
        EXPECT_EQ(chain.error().code, ErrorCode::PlatformUnsupported);
        EXPECT_NE(QString::fromStdString(chain.error().message).indexOf(QStringLiteral("框")), -1) << "回绝时没指替代做法：实际是 " << chain.error().message;
        return;
    }

    if (!chain)
    {
        EXPECT_NE(chain.error().code, ErrorCode::PlatformUnsupported) << "能力位说有，这一句却回绝：实际是 " << chain.error().message;
    }
}

namespace
{
    /// EnumWindows 收集用：除探针之外全部可见顶层窗都进排除名单
    struct ExcludeAllButProbe
    {
        std::vector<quintptr> handles;  ///< 收集到的句柄
        quintptr              keep = 0; ///< 这一扇不排除（探针自己）
    };

    BOOL CALLBACK collectOtherWindows(const HWND window, const LPARAM parameter)
    {
        auto *const collected = reinterpret_cast<ExcludeAllButProbe *>(parameter);
        if (IsWindowVisible(window) != 0 && reinterpret_cast<quintptr>(window) != collected->keep)
        {
            collected->handles.push_back(reinterpret_cast<quintptr>(window));
        }
        return TRUE;
    }
} // namespace

/**
 * @brief 钉住元素链能穿过遮罩形状的置顶窗认到下面的界面，并且真的钻到最细一级
 * @details 与生产同形：整块覆盖的置顶工具窗（截图遮罩就是这个形状）+ 排除名单里它的句柄。
 *          判据是「最深一级落在按钮那块里」：排除名单失效会锚到别的窗上，下钻断在任何一层都到不了按钮。
 *          排除名单把「除探针外全部可见顶层窗」都收进去——锚定探针这一步就与桌面上的 z 序无关，
 *          用例不用赌探针能升到最上面（用户正开着别的窗口时那是会变的现场）；
 *          覆盖窗也在名单里，于是「顶上的那扇被跳过、继续往下找」这一步照样被验到。
 *          收尾顺带量一轮耗时读数（不断言时间：那是机器现场）。
 */
TEST(PlatformIntegration, ElementChainDescendsIntoTheWindowUnderThePoint)
{
    ensureApplication();
    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);
    if (!integration->capabilities().uiElements)
    {
        GTEST_SKIP() << "本平台没有界面元素检测：降级出口由上一条用例钉住";
    }
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，探针摆不出来";
    }

    QWidget probe;
    probe.setWindowTitle(QStringLiteral("智录元素检测探针"));
    probe.resize(520, 380);
    auto *const button = new QPushButton(QStringLiteral("叶片"), &probe);
    button->setGeometry(40, 60, 160, 48);
    probe.show();
    QCoreApplication::processEvents();

    // 遮罩形状的覆盖窗：置顶 + 工具窗，盖住探针整块——截图遮罩盖住桌面的样子
    QWidget cover;
    cover.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    cover.setGeometry(probe.frameGeometry());
    cover.show();
    QCoreApplication::processEvents();

    const auto buttonCenter = button->mapToGlobal(button->rect().center());
    const auto buttonGlobal = QRect{button->mapToGlobal(QPoint{0, 0}), button->size()};

    ExcludeAllButProbe exclusion;
    exclusion.keep = static_cast<quintptr>(probe.winId());
    EnumWindows(collectOtherWindows, reinterpret_cast<LPARAM>(&exclusion));
    ASSERT_FALSE(exclusion.handles.empty()) << "一扇别的窗都没收到，排除名单等于没立起来";

    std::vector<QRect> chain;
    bool               reached  = false;
    const auto         deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    do
    {
        QCoreApplication::processEvents();
        if (const auto queried = integration->elementChainAtPoint(buttonCenter, exclusion.handles); queried)
        {
            chain   = *queried;
            reached = !chain.empty() && buttonGlobal.adjusted(-4, -4, 4, 4).contains(chain.front());
        }
        if (!reached)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
    } while (!reached && std::chrono::steady_clock::now() < deadline);

    ASSERT_TRUE(reached) << "元素链没钻到探针按钮上：排除名单或按包含关系的下钻断在了中间某一层";

    // 链里每一级都该套住这个点：下钻就是按包含关系走的
    for (const auto &rect: chain)
    {
        EXPECT_TRUE(rect.contains(buttonCenter)) << "某一级不套住光标点，说明包含关系判错了";
    }
    EXPECT_LT(chain.front().width(), probe.width()) << "最深一级还是整扇窗口那么宽，下钻一步都没走";
    EXPECT_TRUE(buttonGlobal.contains(chain.front()) || chain.front().contains(buttonGlobal)) << "最深一级与按钮没有包含关系，认到的是别处";

    // 拔屏/改分辨率后的陈旧坐标：不在任何一块屏上的点要当场拒绝，不编一块出来
    const auto offscreen = integration->elementChainAtPoint(QPoint{-100000, -100000}, {});
    ASSERT_FALSE(offscreen.has_value()) << "不在任何屏上的点居然算出了元素链";
    EXPECT_EQ(offscreen.error().code, ErrorCode::InvalidArgument);

    // 读数（不断言时间）：探针窗、链深若干，一次悬停问询的中位耗时
    std::vector<double> costs;
    for (int round = 0; round < 20; ++round)
    {
        QElapsedTimer timer;
        timer.start();
        if (integration->elementChainAtPoint(buttonCenter, exclusion.handles))
        {
            costs.push_back(static_cast<double>(timer.nsecsElapsed()) / 1'000'000.0);
        }
    }
    if (!costs.empty())
    {
        std::ranges::sort(costs);
        std::cout << "[读数] 元素链一次查询中位耗时：" << costs[costs.size() / 2] << "ms（探针窗、链深 " << chain.size() << "、20 轮）" << std::endl;
    }
}

/**
 * @brief 钉住元素描述与元素链认到的是同一个元素
 * @details 两者共用同一段认窗与下钻，元素描述只交最深一级；判据是名字、控件类型标签、窗口标题与矩形
 *          都落在那颗探针按钮上。环境里没有 UIA 或没有桌面时跳过——标签与替身用例各管其余部分。
 */
TEST(PlatformIntegration, UiElementAtPointDescribesTheButtonUnderThePoint)
{
    ensureApplication();
    const auto integration = createPlatformIntegration();
    ASSERT_NE(integration, nullptr);
    if (!integration->capabilities().uiElements)
    {
        GTEST_SKIP() << "本平台没有界面元素检测：能力位那条用例已钉住降级出口";
    }
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕可枚举，探针摆不出来";
    }

    QWidget probe;
    probe.setWindowTitle(QStringLiteral("智录元素描述探针"));
    probe.resize(520, 380);
    auto *const button = new QPushButton(QStringLiteral("叶片"), &probe);
    button->setGeometry(40, 60, 160, 48);
    probe.show();
    QCoreApplication::processEvents();

    const auto buttonCenter = button->mapToGlobal(button->rect().center());

    ExcludeAllButProbe exclusion;
    exclusion.keep = static_cast<quintptr>(probe.winId());
    EnumWindows(collectOtherWindows, reinterpret_cast<LPARAM>(&exclusion));
    ASSERT_FALSE(exclusion.handles.empty()) << "一扇别的窗都没收到，排除名单等于没立起来";

    // UIA 提供器可能比窗口晚一步就绪：有界地等它答出按钮名字，等不到再由断言判红
    std::optional<GyanisScribe::Platform::UiElementInfo> described;
    const auto                                            deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    do
    {
        QCoreApplication::processEvents();
        if (const auto queried = integration->uiElementAtPoint(buttonCenter, exclusion.handles); queried)
        {
            described = *queried;
        }
        if (!described || described->name != QStringLiteral("叶片"))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
    } while ((!described || described->name != QStringLiteral("叶片")) && std::chrono::steady_clock::now() < deadline);

    ASSERT_TRUE(described.has_value()) << "探针按钮下没拿到元素描述";
    EXPECT_EQ(described->name, QStringLiteral("叶片")) << "元素名没落到按钮上：下钻断在了中间某一层";
    EXPECT_EQ(described->controlType, QStringLiteral("按钮")) << "控件类型标签与 UIA 报的类型对不上：实际是 " << described->controlType.toStdString();
    EXPECT_EQ(described->windowTitle, probe.windowTitle()) << "窗口标题该取顶层窗口那一份";
    const auto processName = described->processName;
    const bool bareExeName = processName.isEmpty() || (processName.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive) && !processName.contains(QLatin1Char('\\'))
                                                       && !processName.contains(QLatin1Char('/')));
    EXPECT_TRUE(bareExeName) << "进程名要么为空，要么是不含路径的可执行文件名：实际是 " << processName.toStdString();
    EXPECT_TRUE(described->logicalGlobal.adjusted(-4, -4, 4, 4).contains(buttonCenter))
            << "元素矩形没套住按钮中心：矩形 " << described->logicalGlobal.x() << ',' << described->logicalGlobal.y() << ' ' << described->logicalGlobal.width()
            << '×' << described->logicalGlobal.height() << "，按钮中心 " << buttonCenter.x() << ',' << buttonCenter.y();

    // 同一次命中，带元数据的链必须与 uiElementAtPoint 指的是同一个元素
    const auto rectChain     = integration->elementChainAtPoint(buttonCenter, exclusion.handles);
    const auto metadataChain = integration->uiElementChainAtPoint(buttonCenter, exclusion.handles);
    ASSERT_TRUE(rectChain.has_value()) << rectChain.error().message;
    ASSERT_TRUE(metadataChain.has_value()) << metadataChain.error().message;
    ASSERT_FALSE(metadataChain->empty());
    // 两条链认的是同一批元素：一个逐级给矩形，一个逐级给描述，长度必须一一对应
    EXPECT_EQ(metadataChain->size(), rectChain->size())
            << "矩形链 " << rectChain->size() << " 级，元数据链 " << metadataChain->size() << " 级：两条链认到的不是同一批元素";
    EXPECT_FALSE(metadataChain->front().name.isEmpty());
    EXPECT_FALSE(metadataChain->front().controlType.isEmpty());
    EXPECT_FALSE(metadataChain->front().logicalGlobal.isEmpty());
    EXPECT_TRUE(metadataChain->front().logicalGlobal.adjusted(-4, -4, 4, 4).contains(buttonCenter))
            << "元数据链首的矩形没套住按钮中心：矩形 " << metadataChain->front().logicalGlobal.x() << ',' << metadataChain->front().logicalGlobal.y() << ' '
            << metadataChain->front().logicalGlobal.width() << '×' << metadataChain->front().logicalGlobal.height() << "，按钮中心 " << buttonCenter.x() << ','
            << buttonCenter.y();
    const auto deepest = integration->uiElementAtPoint(buttonCenter, exclusion.handles);
    ASSERT_TRUE(deepest.has_value());
    ASSERT_TRUE(deepest->has_value());
    EXPECT_EQ((*deepest)->name, metadataChain->front().name);
    EXPECT_EQ((*deepest)->controlType, metadataChain->front().controlType);
    // 链从最深往窗口根排：根矩形不小于最深矩形
    EXPECT_GE(metadataChain->back().logicalGlobal.width(), metadataChain->front().logicalGlobal.width());

    // 拔屏/改分辨率后的陈旧坐标：与元素链同一条拒绝面，不在任何屏上的点不编元素出来
    const auto offscreen = integration->uiElementAtPoint(QPoint{-100000, -100000}, {});
    ASSERT_FALSE(offscreen.has_value()) << "不在任何屏上的点居然算出了元素描述";
    EXPECT_EQ(offscreen.error().code, ErrorCode::InvalidArgument);
}

/**
 * @brief 钉住 Qt 取值到 Win32 取值域的转换与拒绝面
 */
TEST(Win32HotkeyMapping, ConvertsSupportedVocabulary)
{
    EXPECT_EQ(*GyanisScribe::Platform::toWin32ModifierMask(Qt::ControlModifier), static_cast<quint32>(MOD_CONTROL));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32ModifierMask(Qt::AltModifier), static_cast<quint32>(MOD_ALT));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32ModifierMask(Qt::ShiftModifier), static_cast<quint32>(MOD_SHIFT));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32ModifierMask(Qt::MetaModifier), static_cast<quint32>(MOD_WIN));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32ModifierMask(Qt::ControlModifier | Qt::AltModifier), static_cast<quint32>(MOD_CONTROL | MOD_ALT))
            << "两个修饰键并起来应当各占一位，少一位就注册成了别的组合";
    EXPECT_EQ(*GyanisScribe::Platform::toWin32ModifierMask(Qt::NoModifier), 0U) << "空集交回 0，缺修饰键那条由 Hotkey 层判";

    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_A), static_cast<quint32>(0x41));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_Z), static_cast<quint32>(0x5A));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_0), static_cast<quint32>(0x30));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_9), static_cast<quint32>(0x39));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_Space), static_cast<quint32>(VK_SPACE));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_F1), static_cast<quint32>(VK_F1));
    EXPECT_EQ(*GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_F24), static_cast<quint32>(VK_F1 + 23)) << "功能键段步长不对，F24 会撞到别的键";

    // 拒绝面：键盘区修饰键与不在允许段的键都要回绝，不许就近取一个
    const auto unsupportedModifier = GyanisScribe::Platform::toWin32ModifierMask(Qt::KeypadModifier);
    ASSERT_FALSE(unsupportedModifier.has_value()) << "Keypad 在 RegisterHotKey 里没有对应位，静默丢掉会注册出另一个组合";
    EXPECT_EQ(unsupportedModifier.error().code, ErrorCode::InvalidArgument);

    const auto unsupportedKey = GyanisScribe::Platform::toWin32VirtualKey(Qt::Key_Question);
    ASSERT_FALSE(unsupportedKey.has_value()) << "符号键随键盘布局变位，不能当全局热键";
    EXPECT_EQ(unsupportedKey.error().code, ErrorCode::InvalidArgument);
}

/**
 * @brief 钉住登记全局热键时带上「不自动重复」这一位，同时不碰修饰键那几位
 * @details 少了 MOD_NOREPEAT，按住热键不放会按系统的键盘重复率反复发 WM_HOTKEY：
 *          框选遮罩被反复重建，正在拖的选区被丢。判据只认这一位与修饰键的并集，
 *          不复用 toWin32ModifierMask 的现有取值，免得实现漏掉这一位时两边一起绿。
 */
TEST(Win32HotkeyMapping, HotkeyRegistrationFlagsRequestNoRepeat)
{
    // Windows 7 起可用的 MOD_NOREPEAT，值写在 WinUser.h 里
    constexpr quint32 kNoRepeat = 0x4000U;
    const std::array masks{
            quint32{0U},
            static_cast<quint32>(MOD_CONTROL),
            static_cast<quint32>(MOD_CONTROL | MOD_ALT),
            static_cast<quint32>(MOD_SHIFT | MOD_WIN),
    };

    for (const auto mask: masks)
    {
        const quint32 flags = hotkeyRegistrationFlags(mask);
        EXPECT_EQ(flags & kNoRepeat, kNoRepeat) << "掩码 " << mask << " 的登记实参没带不重复位：按住热键会反复触发";
        EXPECT_EQ(flags & ~kNoRepeat, mask) << "加不重复位时改动了修饰键那几位，登记出来的是另一个组合";
    }
}

/**
 * @brief 钉住开机启动项那条命令行的拼法：路径必须带引号，分隔符必须是反斜杠
 * @details 装到 Program Files 这类带空格的目录下时，不加引号的路径会被 Windows 按空格切成两截，
 *          开机时起不来且不留任何提示；正斜杠的路径会被壳层的 Run 枚举跳过，所以 Qt
 *          给出的 applicationFilePath() 要先换成反斜杠；空路径要交回空串，由调用方去报
 *          「取不到自身路径」。
 */
TEST(Win32Autostart, QuotesTheExecutablePathForTheRunKey)
{
    const auto command = autostartCommandLine(QStringLiteral("C:\\Program Files\\GyanisScribe\\GyanisScribe.exe"));
    EXPECT_EQ(command, QStringLiteral("\"C:\\Program Files\\GyanisScribe\\GyanisScribe.exe\"")) << "带空格的路径必须整条被引号包住";

    const auto forwardSlashCommand = autostartCommandLine(QStringLiteral("C:/Program Files/GyanisScribe/GyanisScribe.exe"));
    EXPECT_EQ(forwardSlashCommand, QStringLiteral("\"C:\\Program Files\\GyanisScribe\\GyanisScribe.exe\""))
            << "Qt 的 applicationFilePath 给的是正斜杠，写进 Run 项前要换成反斜杠";

    EXPECT_TRUE(autostartCommandLine(QString{}).isEmpty()) << "取不到路径时交回空串，让调用方去报错";
    EXPECT_TRUE(autostartCommandLine(QStringLiteral("   ")).isEmpty()) << "纯空白不算路径";
}

/**
 * @brief 钉住 StartupApproved 状态字节的读法：首字节最低位是禁用位，偶数状态仍允许启动
 * @details 系统「启动」设置关闭条目时会保留 Run 值，只在 StartupApproved\Run 写状态；首字节
 *          为 1/3/7 表示禁用，0/2/4/6 表示允许。0x04 在本机 Windows 的 SecurityHealth 条目里
 *          出现过，不能被误判成禁用。
 */
TEST(Win32Autostart, StartupApprovedOddStatesDisableAndEvenStatesStayEnabled)
{
    EXPECT_FALSE(isAutostartDisabledByShell(QByteArray{})) << "没写过状态时按系统默认的允许启动";
    EXPECT_FALSE(isAutostartDisabledByShell(QByteArray::fromHex("020000000000000000000000"))) << "0x02 是启用";
    EXPECT_FALSE(isAutostartDisabledByShell(QByteArray::fromHex("040000000000000000000000"))) << "0x04 仍是允许启动";
    EXPECT_FALSE(isAutostartDisabledByShell(QByteArray::fromHex("060000000000000000000000"))) << "0x06 是启用";
    EXPECT_TRUE(isAutostartDisabledByShell(QByteArray::fromHex("010000000000000000000000"))) << "0x01 是禁用";
    EXPECT_TRUE(isAutostartDisabledByShell(QByteArray::fromHex("030000000000000000000000"))) << "0x03 是禁用";
    EXPECT_TRUE(isAutostartDisabledByShell(QByteArray::fromHex("070000000000000000000000"))) << "0x07 是禁用";
}

/**
 * @brief 钉住「把顶层窗口排除在屏幕捕获之外」的能力位与实际给果同解
 * @details 实时取景的遮罩盖满整屏，不排除就会被抓进下一帧，用户看到的实时画面里永远压着一块假桌面。
 *          判据是读回窗口的显示亲和性：报成功而系统里那一位没变，实时取景照样是糊的，
 *          所以光看调用返回值不够，得问系统要回来。
 */
TEST(PlatformIntegration, CaptureExclusionCapabilityMatchesTheOutcome)
{
    ensureApplication();
    if (QGuiApplication::screens().isEmpty())
    {
        GTEST_SKIP() << "这个环境没有屏幕，建不出可排除的顶层窗口";
    }

    const auto integration = createPlatformIntegration();
    ASSERT_TRUE(integration->capabilities().captureExclusion) << "Windows 能力位没开：截图遮罩不会启用实时取景";

    QWidget window;
    window.setWindowTitle(QStringLiteral("GyanisScribe capture exclusion probe"));
    window.resize(120, 80);
    window.show();
    QApplication::processEvents();
    ASSERT_NE(window.winId(), 0U) << "窗口没有原生句柄，排除无处可落";

    const auto excluded = integration->excludeWindowFromCapture(static_cast<quintptr>(window.winId()));
    ASSERT_TRUE(excluded) << "排除调用失败：" << excluded.error().message;

    DWORD affinity = 0;
    ASSERT_TRUE(GetWindowDisplayAffinity(reinterpret_cast<HWND>(window.winId()), &affinity)) << "读不回窗口的显示亲和性";
    EXPECT_EQ(affinity, static_cast<DWORD>(WDA_EXCLUDEFROMCAPTURE));
}

/**
 * @brief 钉住捕获排除的 OS build 门禁：Windows 10 2004（19041）起才把 WDA_EXCLUDEFROMCAPTURE 当排除
 * @details 更老的系统上该 API 不报错却按 WDA_MONITOR 生效（窗口被拍成黑块），必须按版本提前拒绝；
 *          Windows 11 仍报主版本 10、内部版本 22000+，所以内部版本必须单独覆盖。
 */
TEST(WindowsIntegration, CaptureExclusionRequiresWindows10Version2004OrNewer)
{
    EXPECT_FALSE(isCaptureExclusionSupported(6, 7601));
    EXPECT_FALSE(isCaptureExclusionSupported(10, 10240));
    EXPECT_FALSE(isCaptureExclusionSupported(10, 17763));
    EXPECT_FALSE(isCaptureExclusionSupported(10, 18362));
    EXPECT_FALSE(isCaptureExclusionSupported(10, 18363));
    EXPECT_FALSE(isCaptureExclusionSupported(10, 19040));
    EXPECT_TRUE(isCaptureExclusionSupported(10, 19041));
    EXPECT_TRUE(isCaptureExclusionSupported(10, 19042));
    EXPECT_TRUE(isCaptureExclusionSupported(10, 19045));
    EXPECT_TRUE(isCaptureExclusionSupported(10, 22000));
    EXPECT_TRUE(isCaptureExclusionSupported(10, 22631));
    EXPECT_TRUE(isCaptureExclusionSupported(10, 26100));
    EXPECT_TRUE(isCaptureExclusionSupported(11, 1));
}
