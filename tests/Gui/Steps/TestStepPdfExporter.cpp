// PDF 导出的三件事：空步骤直接拒绝、有截图时图片真的进了 PDF、写不出去时不留半份文件。

#include "Gui/Steps/StepPdfExporter.h"

#include "Base/Types.h"
#include "Core/Steps/StepTypes.h"

#include <QApplication>
#include <QColor>
#include <QDateTime>
#include <QImage>
#include <QPrinter>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <future>
#include <atomic>
#include <thread>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using GyanisScribe::Base::ErrorCode;
using GyanisScribe::Core::RecordedStep;
using GyanisScribe::Core::StepKind;
using GyanisScribe::Gui::writeStepPdfForTesting;
using GyanisScribe::Gui::writeStepPdf;

namespace
{
    /// 临时目录里的一个文件路径，文件本身尚未创建
    std::filesystem::path tempPath(const QTemporaryDir &directory, const wchar_t *name)
    {
        return std::filesystem::path{directory.path().toStdWString()} / name;
    }

    /// PDF 里页面对象的个数：每页一个 /Type /Page，页树节点另有 /Type /Pages
    std::size_t pageObjectCount(const std::string &pdfBytes)
    {
        const auto countOccurrences = [&pdfBytes](const std::string_view token)
        {
            std::size_t count = 0;
            for (auto position = pdfBytes.find(token); position != std::string::npos; position = pdfBytes.find(token, position + token.size()))
            {
                ++count;
            }
            return count;
        };
        return countOccurrences("/Type /Page") - countOccurrences("/Type /Pages");
    }

    /// 造一张噪点图：纯色块会被压缩到极小，比较文件大小时看不出图片有没有进去
    QImage noisyImage(const int width, const int height)
    {
        QImage image{width, height, QImage::Format_ARGB32_Premultiplied};
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                image.setPixelColor(x, y, QColor{(x * 37 + y * 11) % 256, (x * 17 + y * 29) % 256, (x * 7 + y * 53) % 256});
            }
        }
        return image;
    }

    /// 临时目录里的普通文件名集合，用来核对有没有残留的临时 PDF
    std::set<std::filesystem::path> directoryEntries(const QTemporaryDir &directory)
    {
        std::set<std::filesystem::path> names;
        for (const auto &entry : std::filesystem::directory_iterator{directory.path().toStdWString()})
        {
            names.insert(entry.path().filename());
        }
        return names;
    }

    /// 目标里原本放着的旧 PDF 字节，替换成功之前不能变
    std::string oldPdfBytes()
    {
        return "OLD-PDF-BYTES-THAT-MUST-SURVIVE";
    }

    /// 在目标位置预置一份旧文件并返回它的路径
    std::filesystem::path existingPdf(const QTemporaryDir &directory, const wchar_t *name)
    {
        const auto path = tempPath(directory, name);
        std::ofstream stream{path, std::ios::binary};
        stream << oldPdfBytes();
        return path;
    }

    /// 读出文件全部字节，文件不存在时返回空串
    std::string readBytes(const std::filesystem::path &path)
    {
        std::ifstream stream{path, std::ios::binary};
        return std::string{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
    }

    /// 只有一步的手动记录，够写出一份最小 PDF
    RecordedStep oneStep()
    {
        RecordedStep step;
        step.kind        = StepKind::Manual;
        step.description = QStringLiteral("已有旧文件的一步");
        return step;
    }
} // namespace

/// 一步中文说明也要生成真实文件，不能只返回成功
TEST(StepPdfExporter, WritesANonEmptyPdf)
{
    QTemporaryDir                    dir;
    GyanisScribe::Core::RecordedStep step;
    step.kind          = GyanisScribe::Core::StepKind::Manual;
    step.description   = QStringLiteral("唯一一步");
    const auto path    = tempPath(dir, L"tutorial.pdf");
    const auto written = writeStepPdf(path, {step}, QDateTime::currentDateTime());
    ASSERT_TRUE(written.has_value()) << written.error().message;
    ASSERT_TRUE(std::filesystem::exists(path));
    EXPECT_GT(std::filesystem::file_size(path), 2048u);
}

/// 没有步骤时不写文件，返回带中文原因的 InvalidArgument
TEST(StepPdfExporter, RejectsEmptySteps)
{
    QTemporaryDir dir;
    const auto    path    = tempPath(dir, L"empty.pdf");
    const auto    written = writeStepPdf(path, {}, QDateTime::currentDateTime());
    ASSERT_FALSE(written.has_value());
    EXPECT_EQ(written.error().code, ErrorCode::InvalidArgument);
    EXPECT_FALSE(written.error().message.empty());
    EXPECT_FALSE(std::filesystem::exists(path));
}

/// 截图经 ImageResource 注册进文档后，PDF 应该比同一步没有图时更大
TEST(StepPdfExporter, EmbedsTheScreenshot)
{
    QTemporaryDir dir;
    RecordedStep  textOnly;
    textOnly.kind        = StepKind::Manual;
    textOnly.description = QStringLiteral("只有说明");

    const auto textPath = tempPath(dir, L"text-only.pdf");
    ASSERT_TRUE(writeStepPdf(textPath, {textOnly}, QDateTime::currentDateTime()).has_value());
    const auto textOnlySize = std::filesystem::file_size(textPath);

    const auto imagePath = tempPath(dir, L"shot.png");
    ASSERT_TRUE(noisyImage(320, 180).save(QString::fromStdWString(imagePath.wstring()), "PNG"));

    RecordedStep withImage  = textOnly;
    withImage.imagePath     = QString::fromStdWString(imagePath.wstring());
    const auto imagePdfPath = tempPath(dir, L"with-image.pdf");
    ASSERT_TRUE(writeStepPdf(imagePdfPath, {withImage}, QDateTime::currentDateTime()).has_value());
    EXPECT_GT(std::filesystem::file_size(imagePdfPath), textOnlySize);

    // 文件变大也可能只是多了一页文字；直接找 PDF 里的图片对象，确认截图真的嵌进去了
    std::ifstream     pdfStream{imagePdfPath, std::ios::binary};
    const std::string pdfBytes{std::istreambuf_iterator<char>{pdfStream}, std::istreambuf_iterator<char>{}};
    EXPECT_NE(pdfBytes.find("/Subtype /Image"), std::string::npos);
}

/// 三步短文字按流式排版留在同一页，分页由可用高度决定，不是每步强开一页
TEST(StepPdfExporter, FlowsStepsWithoutForcedPageBreak)
{
    QTemporaryDir             dir;
    std::vector<RecordedStep> steps;
    for (const auto *text: {L"第一步", L"第二步", L"第三步"})
    {
        RecordedStep step;
        step.kind        = StepKind::Manual;
        step.description = QString::fromWCharArray(text);
        steps.push_back(step);
    }

    const auto path    = tempPath(dir, L"flow.pdf");
    const auto written = writeStepPdf(path, steps, QDateTime::currentDateTime());
    ASSERT_TRUE(written.has_value()) << written.error().message;

    std::ifstream     pdfStream{path, std::ios::binary};
    const std::string pdfBytes{std::istreambuf_iterator<char>{pdfStream}, std::istreambuf_iterator<char>{}};
    ASSERT_FALSE(pdfBytes.empty());
    EXPECT_EQ(pageObjectCount(pdfBytes), 1u) << "三步短文字被拆成了多页";
}

/// 输出目录建不出来时返回错误，并且目标位置不能留下半份文件
TEST(StepPdfExporter, ReportsWriteFailureWithoutLeavingAFile)
{
    QTemporaryDir dir;
    const auto    blocker = tempPath(dir, L"blocker");
    {
        std::ofstream stream{blocker};
        stream << "not a directory";
    }

    RecordedStep step;
    step.kind        = StepKind::Manual;
    step.description = QStringLiteral("写不出去的一步");

    const auto path    = blocker / L"tutorial.pdf";
    const auto written = writeStepPdf(path, {step}, QDateTime::currentDateTime());
    ASSERT_FALSE(written.has_value());
    EXPECT_FALSE(written.error().message.empty());
    EXPECT_FALSE(std::filesystem::exists(path));
}

/// 打印失败且已写出半份 PDF 时：旧文件字节原样保留，半份临时文件被清掉
TEST(StepPdfExporter, KeepsExistingPdfWhenPrintingFails)
{
    QTemporaryDir dir;
    const auto    target = existingPdf(dir, L"tutorial.pdf");
    QString       firstOutputName;
    int           calls = 0;

    const auto printPartialThenFail = [&](QPrinter &printer, QTextDocument &)
    {
        ++calls;
        const QString outputName = printer.outputFileName();
        if (calls == 1)
        {
            firstOutputName = outputName;
        }
        std::ofstream partial{outputName.toStdWString(), std::ios::binary};
        partial << "%PDF-partial";
        return false;
    };

    const auto written =
            writeStepPdfForTesting(target, {oneStep()}, QDateTime::currentDateTime(), printPartialThenFail);
    ASSERT_FALSE(written.has_value());
    EXPECT_EQ(written.error().code, ErrorCode::FileWriteFailed);
    EXPECT_FALSE(written.error().message.empty());
    EXPECT_EQ(readBytes(target), oldPdfBytes());
    ASSERT_FALSE(firstOutputName.isEmpty());
    const auto tempPathUsed = std::filesystem::path{firstOutputName.toStdWString()};
    EXPECT_NE(tempPathUsed.lexically_normal(), target.lexically_normal()) << "打印前不该先动目标文件";
    EXPECT_EQ(tempPathUsed.parent_path().lexically_normal(), target.parent_path().lexically_normal());
    EXPECT_FALSE(std::filesystem::exists(tempPathUsed)) << "半份临时文件没有清理";
    const std::set<std::filesystem::path> expected{target.filename()};
    EXPECT_EQ(directoryEntries(dir), expected) << "目录里留下了临时文件";

    // 再次失败用另一个唯一名字，不会与上次的临时文件互相覆盖
    QString secondOutputName;
    const auto second = writeStepPdfForTesting(target, {oneStep()}, QDateTime::currentDateTime(),
                                               [&](QPrinter &printer, QTextDocument &)
                                               {
                                                   secondOutputName = printer.outputFileName();
                                                   return false;
                                               });
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(readBytes(target), oldPdfBytes());
    EXPECT_NE(secondOutputName, firstOutputName);
    EXPECT_EQ(directoryEntries(dir), expected);
}

/// 回调声称成功却没写出任何字节：同样不能动旧文件，也不能报成功
TEST(StepPdfExporter, KeepsExistingPdfWhenPrintProducesNothing)
{
    QTemporaryDir dir;
    const auto    target = existingPdf(dir, L"tutorial.pdf");

    const auto written = writeStepPdfForTesting(target, {oneStep()}, QDateTime::currentDateTime(),
                                               [](QPrinter &, QTextDocument &)
                                               {
                                                   return true;
                                               });
    ASSERT_FALSE(written.has_value());
    EXPECT_EQ(written.error().code, ErrorCode::FileWriteFailed);
    EXPECT_FALSE(written.error().message.empty());
    EXPECT_EQ(readBytes(target), oldPdfBytes());
    const std::set<std::filesystem::path> expected{target.filename()};
    EXPECT_EQ(directoryEntries(dir), expected) << "空产出后留下了临时文件";
}

/// 正常打印后，旧内容被新 PDF 完整替换，临时文件不留在目录里
TEST(StepPdfExporter, ReplacesExistingPdfOnlyAfterSuccessfulPrint)
{
    QTemporaryDir dir;
    const auto    target  = existingPdf(dir, L"tutorial.pdf");
    const auto    written = writeStepPdf(target, {oneStep()}, QDateTime::currentDateTime());
    ASSERT_TRUE(written.has_value()) << written.error().message;

    const std::string pdfBytes = readBytes(target);
    ASSERT_FALSE(pdfBytes.empty());
    EXPECT_NE(pdfBytes, oldPdfBytes()) << "旧文件内容没有被替换";
    EXPECT_EQ(pdfBytes.rfind("%PDF", 0), 0u) << "替换后的文件不是 PDF";
    EXPECT_GT(pdfBytes.size(), 2048u);
    const std::set<std::filesystem::path> expected{target.filename()};
    EXPECT_EQ(directoryEntries(dir), expected) << "成功后留下了临时文件";
}

/// 目标不可替换（只读）时：返回错误，旧字节原样保留，临时文件被清理
TEST(StepPdfExporter, KeepsExistingPdfWhenTargetCannotBeReplaced)
{
    QTemporaryDir dir;
    const auto    target = existingPdf(dir, L"tutorial.pdf");

    std::error_code permissionError;
    const auto readOnly = std::filesystem::perms::owner_read | std::filesystem::perms::group_read |
                          std::filesystem::perms::others_read;
    std::filesystem::permissions(target, readOnly, std::filesystem::perm_options::replace, permissionError);
    ASSERT_FALSE(permissionError) << permissionError.message();

    const auto written = writeStepPdf(target, {oneStep()}, QDateTime::currentDateTime());
    std::error_code restoreError;
    const auto writable = std::filesystem::perms::owner_all | std::filesystem::perms::group_all |
                          std::filesystem::perms::others_all;
    std::filesystem::permissions(target, writable, std::filesystem::perm_options::replace, restoreError);
    ASSERT_FALSE(written.has_value());
    EXPECT_EQ(written.error().code, ErrorCode::FileWriteFailed);
    EXPECT_FALSE(written.error().message.empty());
    EXPECT_EQ(readBytes(target), oldPdfBytes());
    const std::set<std::filesystem::path> expected{target.filename()};
    EXPECT_EQ(directoryEntries(dir), expected) << "替换失败后留下了临时文件";
}

/// prepare 与 write 可在工作线程执行：读图标注和排版打印都不回 GUI；预画图重载不读盘，两个 worker 可并发导出不同目标
TEST(StepPdfExporter, PreparedImagesPrintOnWorkerThreadsWithoutReadingDisk)
{
    QTemporaryDir dir;
    const auto imagePath = tempPath(dir, L"shot.png");
    ASSERT_TRUE(noisyImage(320, 180).save(QString::fromStdWString(imagePath.wstring()), "PNG"));

    RecordedStep step        = oneStep();
    step.kind                = StepKind::Click;
    step.imagePath           = QString::fromStdWString(imagePath.wstring());
    step.clickPointInImage   = QPoint{100, 80};
    const std::vector<RecordedStep> steps{step};
    const auto generatedAt = QDateTime::currentDateTime();
    const auto guiThread = std::this_thread::get_id();
    std::atomic<bool> prepareRanOnWorker{false};
    std::future<std::vector<QImage>> preparing = std::async(std::launch::async, [&] {
        prepareRanOnWorker = std::this_thread::get_id() != guiThread;
        return GyanisScribe::Gui::prepareStepPdfImages(steps);
    });

    // worker 读盘并完成标注后删除源截图：后面的 write 只能靠这份预画图，不再读文件
    const auto prepared = preparing.get();
    ASSERT_TRUE(prepareRanOnWorker.load()) << "prepareStepPdfImages 不应在 GUI 线程执行";
    ASSERT_EQ(prepared.size(), 1u);
    ASSERT_FALSE(prepared[0].isNull()) << "worker 读图失败";
    ASSERT_TRUE(std::filesystem::remove(imagePath));
    const auto firstTarget  = tempPath(dir, L"first.pdf");
    const auto secondTarget = tempPath(dir, L"second.pdf");
    auto first  = std::async(std::launch::async, [&] { return writeStepPdf(firstTarget, steps, generatedAt, prepared); });
    auto second = std::async(std::launch::async, [&] { return writeStepPdf(secondTarget, steps, generatedAt, prepared); });
    const auto firstResult  = first.get();
    const auto secondResult = second.get();
    ASSERT_TRUE(firstResult.has_value()) << firstResult.error().message;
    ASSERT_TRUE(secondResult.has_value()) << secondResult.error().message;
    EXPECT_GT(std::filesystem::file_size(firstTarget), 2048u);
    EXPECT_GT(std::filesystem::file_size(secondTarget), 2048u);
    const std::set<std::filesystem::path> expected{firstTarget.filename(), secondTarget.filename()};
    EXPECT_EQ(directoryEntries(dir), expected) << "并发导出留下了临时文件";

    // 预画图为空时按没有截图处理（占位），不回头去磁盘补读；用另起一步避免与带图 PDF 大小比较混入文字页变化
    RecordedStep textOnly = oneStep();
    textOnly.kind        = StepKind::Manual;
    textOnly.description = QStringLiteral("只有说明");
    const auto textTarget = tempPath(dir, L"text-only.pdf");
    const auto textWritten = writeStepPdf(textTarget, {textOnly}, generatedAt);
    ASSERT_TRUE(textWritten.has_value()) << textWritten.error().message;
    const auto missingTarget = tempPath(dir, L"missing.pdf");
    const auto missing = writeStepPdf(missingTarget, {textOnly}, generatedAt, std::vector<QImage>{});
    ASSERT_TRUE(missing.has_value()) << missing.error().message;
    EXPECT_EQ(std::filesystem::file_size(missingTarget), std::filesystem::file_size(textTarget));
    EXPECT_LT(std::filesystem::file_size(missingTarget), std::filesystem::file_size(firstTarget));
}

/// 预准备重载缺项一律按无图：源截图仍在盘上也不能回退读盘或重新标注
TEST(StepPdfExporter, PreparedMissingImagesUsePlaceholderEvenWhenSourceIsReadable)
{
    QTemporaryDir dir;
    const auto imagePath = tempPath(dir, L"still-readable.png");
    ASSERT_TRUE(noisyImage(160, 90).save(QString::fromStdWString(imagePath.wstring()), "PNG"));
    RecordedStep step = oneStep();
    step.kind = StepKind::Click;
    step.imagePath = QString::fromStdWString(imagePath.wstring());
    step.clickPointInImage = QPoint{70, 40};
    const std::vector<RecordedStep> steps{step};
    const auto generatedAt = QDateTime::currentDateTime();

    // 对照证明同一份可读源图在旧同步入口会注册图片；预准备模式不能借空/空元素回退到这一路径。
    const auto baselinePath = tempPath(dir, L"sync-with-image.pdf");
    ASSERT_TRUE(writeStepPdf(baselinePath, steps, generatedAt).has_value());
    EXPECT_NE(readBytes(baselinePath).find("/Subtype /Image"), std::string::npos);
    for (const auto &missing : std::vector<std::vector<QImage>>{std::vector<QImage>{}, std::vector<QImage>{QImage{}}})
    {
        ASSERT_TRUE(std::filesystem::exists(imagePath));
        const auto target = tempPath(dir, missing.empty() ? L"empty-prepared.pdf" : L"null-prepared.pdf");
        const auto result = writeStepPdf(target, steps, generatedAt, missing);
        ASSERT_TRUE(result.has_value()) << result.error().message;
        const auto bytes = readBytes(target);
        ASSERT_GT(bytes.size(), 2048u);
        EXPECT_EQ(bytes.find("/Subtype /Image"), std::string::npos) << "预准备缺项回退读了源截图";
    }
}
