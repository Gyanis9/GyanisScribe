#include "Base/Logger.h"
#include "Core/Settings/SettingsStore.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Core::SettingsStore;

namespace
{
    std::unique_ptr<QCoreApplication> application;

    /// QSettings 的后端位置与 QVariant 的元类型都要在应用对象之后才可靠，用例自己把它立起来
    class SettingsFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            // argv 与 argc 的缓冲要有静态存储期：Qt 只存指针不拷贝，
            // 而 QCoreApplication::applicationDirPath() 这类调用是在装置函数返回之后才读它们。
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestSettingsStore";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QCoreApplication>(argumentCount, arguments);
            QCoreApplication::setOrganizationName(QStringLiteral("Gyanis"));
            QCoreApplication::setApplicationName(QStringLiteral("GyanisScribe-Tests"));
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        /// 每条用例一套 ini 路径，并行跑（ctest 逐用例起进程）时不会共写一份配置
        static std::filesystem::path probePath(std::string_view caseName, std::string_view suffix = "store")
        {
            return std::filesystem::temp_directory_path() / std::format("GyanisScribe-Settings-{}-{}.ini", caseName, suffix);
        }

        static void removeProbeFiles(std::string_view caseName)
        {
            std::error_code ignored;
            for (const auto &suffix: {"store", "target", "export", "source"})
            {
                std::filesystem::remove(probePath(caseName, suffix), ignored);
            }
        }
    };

    std::string readFile(const std::filesystem::path &path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    }

    /// 直接写在配置文本里的原始取值：造的就是「后端里躺着坏值」这一格，而不是走存储接口写进去
    void writeRawValue(const std::filesystem::path &iniFile, const QString &key, const QString &value)
    {
        QSettings raw(QString::fromLocal8Bit(iniFile.string().c_str()), QSettings::IniFormat);
        raw.setValue(key, value);
        raw.sync();
    }
} // namespace

/**
 * @brief 钉住四类取值写下去能读回来，且真的落到文件里（换一个新实例读同一份文件）
 */
TEST_F(SettingsFixture, RoundTripsEveryTypedValue)
{
    const auto caseName = "RoundTrip";
    removeProbeFiles(caseName);
    const auto iniFile = probePath(caseName);

    {
        SettingsStore store(iniFile);
        ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Shots"))).has_value());
        ASSERT_TRUE(store.setValue("Record/Fps", QVariant(30)).has_value());
        ASSERT_TRUE(store.setValue("Capture/CursorHighlight", QVariant(true)).has_value());
        ASSERT_TRUE(store.setValue("Ocr/Languages", QVariant(QStringList{"zh-CN", "en-US"})).has_value());
        ASSERT_TRUE(store.sync().has_value());
    }

    // 新实例 + 原始文件文本双判据：只看内存会漏掉「根本没写盘」这一类失败
    ASSERT_TRUE(std::filesystem::exists(iniFile)) << "sync 之后配置文件不在，路径 " << iniFile.string();
    const auto rawText = readFile(iniFile);
    EXPECT_NE(rawText.find("Screenshot"), std::string::npos) << "文件里没有 Paths/Screenshot 这一项，说明写盘没生效";

    SettingsStore reopened(iniFile);
    EXPECT_EQ(reopened.stringValue("Paths/Screenshot", QString()), QStringLiteral("D:/Shots"));
    EXPECT_EQ(reopened.intValue("Record/Fps", -1), 30);
    EXPECT_TRUE(reopened.boolValue("Capture/CursorHighlight", false));
    EXPECT_EQ(reopened.stringListValue("Ocr/Languages", QStringList()), (QStringList{"zh-CN", "en-US"}));
}

/**
 * @brief 钉住默认值只在「键不存在」时生效，并且存在的键不会被当成缺失
 */
TEST_F(SettingsFixture, MissingKeysFallBackToGivenDefault)
{
    const auto caseName = "MissingKeys";
    removeProbeFiles(caseName);

    SettingsStore store(probePath(caseName));
    EXPECT_EQ(store.stringValue("Paths/NeverSet", QStringLiteral("回落")), QStringLiteral("回落"));
    EXPECT_EQ(store.intValue("Record/NeverSet", 7), 7);
    EXPECT_TRUE(store.boolValue("Capture/NeverSet", true));
    EXPECT_EQ(store.stringListValue("Ocr/NeverSet", QStringList{"x"}), (QStringList{"x"}));
    EXPECT_TRUE(store.allKeys().isEmpty()) << "一个键都没写，allKeys 不该报出条目";
}

/**
 * @brief 钉住坏值按默认值回落，同时后端里的原值不被悄悄改写
 * @details 这一格是 boolValue 的关键：QVariant::toBool() 会把 "maybe" 读成真，
 *          于是「一个拼错的开关」会静默变成「打开」。判据是拿默认值而不是拿真。
 */
TEST_F(SettingsFixture, MalformedValuesFallBackInsteadOfCoercing)
{
    const auto caseName = "Malformed";
    removeProbeFiles(caseName);
    const auto iniFile = probePath(caseName);

    writeRawValue(iniFile, "Record/Fps", "12abc");
    writeRawValue(iniFile, "Capture/CursorHighlight", "maybe");
    writeRawValue(iniFile, "Theme/Mode", "   ");

    // 日志先接到位：回落不许是静默的，这一格同时验「警告真的写进了日志」而不只是代码里有一句
    const auto      logDirectory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Settings-{}-logs", caseName);
    std::error_code cleanupError;
    std::filesystem::remove_all(logDirectory, cleanupError);
    ASSERT_TRUE(GyanisScribe::Base::Logger::initialize(logDirectory).has_value()) << "用例自带的日志目录建不出来";

    SettingsStore store(iniFile);
    EXPECT_EQ(store.intValue("Record/Fps", 15), 15) << "把 \"12abc\" 截断成 12 就是静默变形";
    EXPECT_FALSE(store.boolValue("Capture/CursorHighlight", false)) << "词表外的文本被读成了真，开关的含义就此丢失";
    EXPECT_TRUE(store.boolValue("Capture/CursorHighlight", true)) << "词表外的文本没走回落，默认值起不了作用";
    EXPECT_EQ(store.stringValue("Theme/Mode", QStringLiteral("System")), QStringLiteral("System")) << "空文本应当按缺失处理";
    const auto logText = readFile(logDirectory / "GyanisScribe.log");
    EXPECT_NE(logText.find("不是十进制整数"), std::string::npos) << "整数回落没留日志，配置写错的人永远不会知道";
    EXPECT_NE(logText.find("不在布尔词表"), std::string::npos) << "布尔回落没留日志";
    EXPECT_NE(logText.find("空文本"), std::string::npos) << "文本回落没留日志";
    GyanisScribe::Base::Logger::shutdown();
}

/**
 * @brief 钉住布尔词表的接受面：三种写法都指向同一个真值
 */
TEST_F(SettingsFixture, BooleanVocabularyAcceptsThreeSpellings)
{
    const auto caseName = "BooleanVocabulary";
    removeProbeFiles(caseName);

    SettingsStore store(probePath(caseName));
    for (const auto &spelling: {"true", "1", "yes", "  TRUE  ", "Yes"})
    {
        ASSERT_TRUE(store.setValue("Capture/CursorHighlight", QVariant(QString::fromUtf8(spelling))).has_value());
        EXPECT_TRUE(store.boolValue("Capture/CursorHighlight", false)) << "写法「" << spelling << "」应当被认成打开";
    }
    for (const auto &spelling: {"false", "0", "no", "FALSE"})
    {
        ASSERT_TRUE(store.setValue("Capture/CursorHighlight", QVariant(QString::fromUtf8(spelling))).has_value());
        EXPECT_FALSE(store.boolValue("Capture/CursorHighlight", true)) << "写法「" << spelling << "」应当被认成关闭";
    }
}

/**
 * @brief 钉住空键被拒绝且不发出变更通知
 */
TEST_F(SettingsFixture, EmptyKeyIsRejectedWithoutNotification)
{
    const auto caseName = "EmptyKey";
    removeProbeFiles(caseName);

    SettingsStore store(probePath(caseName));
    int           notified = 0;
    QObject::connect(&store, &SettingsStore::valueChanged, [&notified](const QString &) { ++notified; });

    const auto rejected = store.setValue("", QVariant(1));
    ASSERT_FALSE(rejected.has_value()) << "空键写进去了，后面谁都读不到它，却会占住一次通知";
    EXPECT_EQ(rejected.error().code, ErrorCode::InvalidArgument);
    EXPECT_NE(rejected.error().message.find("键名为空"), std::string::npos) << "文案要写给用户看的中文原因，实际是：" << rejected.error().message;
    EXPECT_EQ(notified, 0) << "失败的写入也发了通知，订阅者会为一个没落地的值去重载";
}

/**
 * @brief 钉住每写一次发一次通知，且通知里带的就是那个键
 */
TEST_F(SettingsFixture, EachSuccessfulWriteNotifiesItsOwnKey)
{
    const auto caseName = "Notify";
    removeProbeFiles(caseName);

    SettingsStore        store(probePath(caseName));
    std::vector<QString> seen;
    QObject::connect(&store, &SettingsStore::valueChanged, [&seen](const QString &key) { seen.push_back(key); });

    ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/A"))).has_value());
    ASSERT_TRUE(store.setValue("Theme/Mode", QVariant(QStringLiteral("Dark"))).has_value());
    // 同键重写两次也要各发一次，否则设置页改完不生效
    ASSERT_TRUE(store.setValue("Theme/Mode", QVariant(QStringLiteral("Light"))).has_value());

    ASSERT_EQ(seen.size(), 3U) << "写入次数与通知条数不同解";
    EXPECT_EQ(seen[0], QStringLiteral("Paths/Screenshot"));
    EXPECT_EQ(seen[1], QStringLiteral("Theme/Mode"));
    EXPECT_EQ(seen[2], QStringLiteral("Theme/Mode"));
    EXPECT_EQ(store.stringValue("Theme/Mode", QString()), QStringLiteral("Light"));
}

/**
 * @brief 钉住空 QVariant 是「删掉这一项」，删完仍发一次变更通知
 * @details 设置页把路径框清空时走的就是这条：写空串会在 INI 里留一条空文本，
 *          读取端每次都按「填坏了」记警告；写成 @Invalid() 又会让 allKeys 与导出
 *          列出这个已经失效的键。订阅者也要收到这一次，界面才会回到默认值。
 */
TEST_F(SettingsFixture, InvalidVariantRemovesTheKeyAndStillNotifies)
{
    const auto caseName = "RemoveKey";
    removeProbeFiles(caseName);
    const auto iniFile = probePath(caseName);

    SettingsStore store(iniFile);
    ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Shots"))).has_value());
    ASSERT_TRUE(store.sync().has_value());
    ASSERT_TRUE(store.allKeys().contains("Paths/Screenshot"));

    std::vector<QString> seen;
    QObject::connect(&store, &SettingsStore::valueChanged, [&seen](const QString &key) { seen.push_back(key); });

    ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant{}).has_value());
    ASSERT_TRUE(store.sync().has_value());

    EXPECT_EQ(store.stringValue("Paths/Screenshot", QStringLiteral("默认")), QStringLiteral("默认")) << "删键之后仍读回旧值";
    EXPECT_FALSE(store.allKeys().contains("Paths/Screenshot")) << "空 QVariant 没删掉这一项：allKeys 与导出仍会列出它";
    ASSERT_EQ(seen.size(), 1U) << "删键没有发出通知，订阅者还停在旧值上";
    EXPECT_EQ(seen[0], QStringLiteral("Paths/Screenshot"));
    EXPECT_EQ(readFile(iniFile).find("Screenshot"), std::string::npos) << "INI 里还留着这一项的键名";

    SettingsStore reopened(iniFile);
    EXPECT_FALSE(reopened.allKeys().contains("Paths/Screenshot")) << "删键没有落盘，换一个实例又读到了";
}

/**
 * @brief 钉住导出→导入这条往返：列表与文本都要原样回到另一份存储里
 */
TEST_F(SettingsFixture, ExportThenImportRestoresIntoAnotherStore)
{
    const auto caseName = "RoundAbout";
    removeProbeFiles(caseName);
    const auto sourceFile = probePath(caseName, "source");
    const auto targetFile = probePath(caseName, "target");
    const auto jsonFile   = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Settings-{}.json", caseName);

    SettingsStore source(sourceFile);
    ASSERT_TRUE(source.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Shots"))).has_value());
    ASSERT_TRUE(source.setValue("Record/Fps", QVariant(24)).has_value());
    ASSERT_TRUE(source.setValue("Ocr/Languages", QVariant(QStringList{"zh-CN", "en-US"})).has_value());
    ASSERT_TRUE(source.sync().has_value());

    ASSERT_TRUE(source.exportToFile(jsonFile).has_value()) << "导出应当成功";
    ASSERT_TRUE(std::filesystem::exists(jsonFile)) << "导出说成功但文件不在：" << jsonFile.string();

    SettingsStore target(targetFile);
    const auto    imported = target.importFromFile(jsonFile);
    ASSERT_TRUE(imported.has_value()) << "导入失败，原因：" << (imported.has_value() ? std::string{} : imported.error().message);
    EXPECT_EQ(imported.value(), 3) << "导入的键数与导出的不符";
    EXPECT_EQ(target.stringValue("Paths/Screenshot", QString()), QStringLiteral("D:/Shots"));
    EXPECT_EQ(target.intValue("Record/Fps", -1), 24);
    EXPECT_EQ(target.stringListValue("Ocr/Languages", QStringList()), (QStringList{"zh-CN", "en-US"})) << "列表在导出里退化成文本，换后端就取不回原来的两项";

    std::error_code ignored;
    std::filesystem::remove(jsonFile, ignored);
}

/**
 * @brief 钉住「路径里有本地码页装不下的字」时导出与导入仍指到同一条路
 * @details Windows 上 std::filesystem::path::string() 按本地 ANSI 码页给窄串（实测本机 ACP=936，
 *          窄串就是 cp936 字节），码页装不下的字会被写成问号，于是「导出成功」而文件躺在另一条路上。
 *          本工程一律走 wstring（Base::Paths::toDisplayText 是同一条规则的唯一出处）。
 *          目录名刻意带上表情符号：只用汉字或西里尔字母时 cp936 装得下，窄串路线自洽，
 *          这条判据就退化成恒过——要它真的能红，得放一个本机码页表示不了的字。
 */
TEST_F(SettingsFixture, ExportAndImportSurviveAPathTheLocalCodepageCannotHold)
{
    const auto caseName = "CjkPath";
    removeProbeFiles(caseName);

    const auto      directory = std::filesystem::temp_directory_path() / QString::fromUtf8("智录-Настройки-设置-📍").toStdWString();
    std::error_code made;
    std::filesystem::create_directories(directory, made);
    ASSERT_FALSE(made) << "造不出这个目录：" << made.message();

    const auto jsonFile = directory / std::format(L"GyanisScribe-Settings-{}.json", QString::fromUtf8("导出设置").toStdWString());

    SettingsStore store(probePath(caseName, "store"));
    ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/截图"))).has_value());
    ASSERT_TRUE(store.sync().has_value());

    ASSERT_TRUE(store.exportToFile(jsonFile).has_value()) << "导出到这条路径应当成功";
    ASSERT_TRUE(std::filesystem::exists(jsonFile)) << "导出报成功，但文件不在这条路上";

    SettingsStore another(probePath(caseName, "target"));
    const auto    imported = another.importFromFile(jsonFile);
    ASSERT_TRUE(imported.has_value()) << "导入失败，原因：" << imported.error().message;
    EXPECT_EQ(another.stringValue("Paths/Screenshot", QString()), QStringLiteral("D:/截图")) << "窄串把路径换成另一条后，读回来的就是另一份文件的内容";

    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
}

/**
 * @brief 钉住导入的拒绝面：文件不存在与文件不是 JSON 对象都要给出原因
 */
TEST_F(SettingsFixture, ImportRejectsUnreadableAndMalformedFiles)
{
    const auto caseName  = "ImportReject";
    const auto absent    = probePath(caseName, "absent");
    const auto malformed = probePath(caseName, "malformed");
    removeProbeFiles(caseName);

    SettingsStore store(probePath(caseName, "store"));

    const auto missingFile = store.importFromFile(absent);
    ASSERT_FALSE(missingFile.has_value()) << "文件不存在却报成功，用户会以为配置已经换掉了";
    EXPECT_EQ(missingFile.error().code, ErrorCode::InvalidArgument);
    EXPECT_NE(missingFile.error().message.find("读不到"), std::string::npos) << "文案要写清是读不到，实际：" << missingFile.error().message;

    {
        std::ofstream file(malformed, std::ios::binary);
        file << "这不是 JSON";
    }
    const auto notAnObject = store.importFromFile(malformed);
    ASSERT_FALSE(notAnObject.has_value()) << "解析不出来却返回成功计数，坏文件会被当成空配置";
    EXPECT_NE(notAnObject.error().message.find("JSON 对象"), std::string::npos) << "文案要指出形状不对，实际：" << notAnObject.error().message;
}

/**
 * @brief 钉住导入先验全份再写：空键必须在动 store 之前被拒
 */
TEST_F(SettingsFixture, ImportRejectsAnEmptyKeyWithoutWritingEarlierKeys)
{
    const auto caseName = "ImportEmptyKey";
    removeProbeFiles(caseName);
    const auto        storeFile = probePath(caseName);
    const auto        jsonFile  = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Settings-{}.json", caseName);
    std::error_code   ignored;
    std::filesystem::remove(jsonFile, ignored);

    SettingsStore store(storeFile);
    ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Old"))).has_value());
    ASSERT_TRUE(store.sync().has_value());

    QJsonObject root;
    root.insert(QString(), QStringLiteral("坏键"));
    root.insert(QStringLiteral("Paths/Screenshot"), QStringLiteral("D:/New"));
    root.insert(QStringLiteral("Record/Fps"), 30);
    {
        std::ofstream file(jsonFile, std::ios::binary);
        const auto    bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
        file.write(bytes.constData(), bytes.size());
    }

    int changes = 0;
    QObject::connect(&store, &SettingsStore::valueChanged, [&changes](const QString &) { ++changes; });

    const auto imported = store.importFromFile(jsonFile);
    ASSERT_FALSE(imported.has_value()) << "空键在预检里就该被拒，不该先写完整份再报错";
    EXPECT_EQ(imported.error().code, ErrorCode::InvalidArgument);
    EXPECT_EQ(store.stringValue("Paths/Screenshot", QString()), QStringLiteral("D:/Old")) << "前面合法的键被写进去了，失败留下半份配置";
    EXPECT_FALSE(store.allKeys().contains("Record/Fps")) << "后面的键在预检阶段根本没该写";
    EXPECT_EQ(changes, 0) << "预检失败却已通知订阅者";

    std::filesystem::remove(jsonFile, ignored);
    std::filesystem::remove(storeFile, ignored);
}

/**
 * @brief 钉住导入数组里的非字符串元素被拒，不被静默转成空串写进配置
 */
TEST_F(SettingsFixture, ImportRejectsNonStringArrayElementsWithoutWritingAnything)
{
    const auto caseName  = "ImportBadArray";
    const auto storeFile = probePath(caseName, "store");
    const auto jsonFile  = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Settings-{}.json", caseName);
    std::error_code ignored;
    std::filesystem::remove(jsonFile, ignored);
    std::filesystem::remove(storeFile, ignored);

    SettingsStore store(storeFile);
    ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Old"))).has_value());
    ASSERT_TRUE(store.sync().has_value());

    QJsonObject root;
    root.insert(QStringLiteral("History/List"), QJsonArray{1, 2});
    root.insert(QStringLiteral("Paths/Screenshot"), QStringLiteral("D:/New"));
    {
        std::ofstream file(jsonFile, std::ios::binary);
        const auto    bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
        file.write(bytes.constData(), bytes.size());
    }

    const auto imported = store.importFromFile(jsonFile);
    ASSERT_FALSE(imported.has_value()) << "数字数组被当成字符串数组导入，原配置会被空串覆盖";
    EXPECT_EQ(imported.error().code, ErrorCode::InvalidArgument);
    EXPECT_NE(imported.error().message.find("History/List"), std::string::npos) << "要写出坏的是哪个键：" << imported.error().message;
    EXPECT_EQ(store.stringValue("Paths/Screenshot", QString()), QStringLiteral("D:/Old")) << "预检失败不该动任何键";

    std::filesystem::remove(jsonFile, ignored);
    std::filesystem::remove(storeFile, ignored);
}

/**
 * @brief 钉住损坏的 INI（FormatError）下写入报失败，不通知订阅者
 */
TEST_F(SettingsFixture, FormatErrorBackendIsReportedAsWriteFailure)
{
    const auto caseName  = "SyncFormat";
    const auto storeFile = probePath(caseName, "store");
    std::error_code ignored;
    std::filesystem::remove(storeFile, ignored);
    {
        std::ofstream file(storeFile, std::ios::binary);
        file << "[Broken\nnot=an ini\n";
    }

    SettingsStore store(storeFile);
    int           changes = 0;
    QObject::connect(&store, &SettingsStore::valueChanged, [&changes](const QString &) { ++changes; });

    const auto written = store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Shots")));
    ASSERT_FALSE(written.has_value()) << "后端格式损坏时写入没落地，却报成功";
    EXPECT_EQ(written.error().code, ErrorCode::FileWriteFailed);
    EXPECT_EQ(changes, 0) << "写入失败却通知了订阅者";

    std::filesystem::remove(storeFile, ignored);
}

/**
 * @brief 钉住 sync 把后端的访问错误交回调用方，不再吞掉
 */
TEST_F(SettingsFixture, SyncReportsAnUnwritableBackend)
{
    const auto caseName  = "SyncAccess";
    const auto directory = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Settings-{}-dir", caseName);
    const auto iniFile   = directory / "store.ini";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::filesystem::create_directories(directory, ignored);
    ASSERT_FALSE(ignored) << "造不出目录：" << ignored.message();

    {
        SettingsStore store(iniFile);
        ASSERT_TRUE(store.setValue("Paths/Screenshot", QVariant(QStringLiteral("D:/Shots"))).has_value())
                << "写入先在内存里成功，真正的失败只在落盘那一步暴露";

        // 用同名普通文件堵住配置目录的位置：Qt 不能在这里建目录，sync 必须把落盘失败报出来
        std::filesystem::remove_all(directory, ignored);
        {
            std::ofstream blocker(directory, std::ios::binary);
            ASSERT_TRUE(blocker.good()) << "造不出占位的同名文件：" << directory.string();
            blocker << "占位";
        }

        const auto flushed = store.sync();
        ASSERT_FALSE(flushed.has_value()) << "配置目录建不出来，sync 却报成功";
        EXPECT_EQ(flushed.error().code, ErrorCode::FileWriteFailed);
        EXPECT_NE(flushed.error().message.find("落盘"), std::string::npos) << "文案要说明落盘失败，实际：" << flushed.error().message;
    }
    std::filesystem::remove(directory, ignored);
}
