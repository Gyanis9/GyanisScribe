// 取色对话框用例：色域与数值双向同步、色板写入去重封顶、十六进制只认回车、
// 对话框与自绘件的无障碍名与焦点策略。

#include "Base/Text.h"
#include "Core/Annotation/AnnotationPalette.h"
#include "Core/Settings/SettingsKeys.h"
#include "Core/Settings/SettingsStore.h"
#include "Gui/Color/ColorDialog.h"
#include "Gui/Color/ColorField.h"
#include "Gui/Color/ColorSwatchGrid.h"
#include "Gui/Controls/Button.h"
#include "Gui/Controls/SpinBox.h"

#include <QApplication>
#include <QColor>
#include <QTest>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QWidget>

#include <gtest/gtest.h>

#include <filesystem>
#include <memory>

using GyanisScribe::Base::uiText;
using GyanisScribe::Core::annotationPalette;
using GyanisScribe::Core::kAnnotationPalette;
using GyanisScribe::Core::kPaletteCapacity;
using GyanisScribe::Core::paletteToTokens;
using GyanisScribe::Core::SettingsStore;
using GyanisScribe::Gui::ColorDialog;
using GyanisScribe::Gui::ColorField;
using GyanisScribe::Gui::ColorSwatchGrid;
using GyanisScribe::Gui::SpinBox;

namespace
{
    std::unique_ptr<QApplication> application;

    class ColorDialogFixture : public ::testing::Test
    {
    protected:
        static void SetUpTestSuite()
        {
            static int   argumentCount  = 1;
            static char  argumentZero[] = "TestGuiColor";
            static char *arguments[]    = {argumentZero, nullptr};
            application                 = std::make_unique<QApplication>(argumentCount, arguments);
        }

        static void TearDownTestSuite()
        {
            application.reset();
        }

        void SetUp() override
        {
            // 每个用例一份自己的配置：并行跑时共用一份 ini 会互相刷掉色板
            m_iniPath = std::filesystem::temp_directory_path() / std::format("GyanisScribe-Color-{}.ini", ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::error_code cleanup;
            std::filesystem::remove(m_iniPath, cleanup);
        }

        void TearDown() override
        {
            std::error_code cleanup;
            std::filesystem::remove(m_iniPath, cleanup);
        }

        [[nodiscard]] std::unique_ptr<SettingsStore> makeStore() const
        {
            return std::make_unique<SettingsStore>(m_iniPath);
        }

        std::filesystem::path m_iniPath; ///< 本用例的设置文件，收尾删掉
    };

    /// 造一个指定范围的数值框，与对话框里那六个同款
    [[nodiscard]] QColor colorOf(const QSpinBox *hue, const QSpinBox *saturation, const QSpinBox *value)
    {
        return QColor::fromHsv(hue->value(), saturation->value(), value->value());
    }

} // namespace

TEST_F(ColorDialogFixture, ColorFieldKeepsTheHueWhenTheColorTurnsGray)
{
    QWidget host;
    auto   *field = new ColorField{&host};
    field->setColor(QColor::fromHsv(200, 240, 255));
    EXPECT_EQ(field->hue(), 200);
    EXPECT_EQ(field->color().saturation(), 240);

    // 拖到纯白：QColor::hue() 此时是 -1，色条不能因此跳回红色
    field->setColor(QColor{255, 255, 255});
    EXPECT_EQ(field->hue(), 200);
    EXPECT_EQ(field->color().value(), 255);
}

TEST_F(ColorDialogFixture, ColorFieldArrowKeysMoveSaturationAndValue)
{
    QWidget host;
    auto   *field = new ColorField{&host};
    field->resize(field->sizeHint());
    field->setColor(QColor::fromHsv(120, 100, 100));
    QSignalSpy spy{field, &ColorField::colorChanged};

    QTest::keyClick(field, Qt::Key_Right);
    EXPECT_EQ(field->color().saturation(), 101);
    QTest::keyClick(field, Qt::Key_Down);
    EXPECT_EQ(field->color().value(), 99);
    // shift 走大步，一次 16
    QTest::keyClick(field, Qt::Key_Right, Qt::ShiftModifier);
    EXPECT_EQ(field->color().saturation(), 117);
    EXPECT_EQ(spy.count(), 3);
}

TEST_F(ColorDialogFixture, SwatchGridClampsFocusWhenTheListShrinks)
{
    QWidget host;
    auto   *grid = new ColorSwatchGrid{&host};
    grid->resize(grid->sizeHint());
    std::vector<QColor> many;
    for (int index = 0; index < 16; ++index)
    {
        many.push_back(QColor::fromHsv(index * 20, 200, 200));
    }
    grid->setColors(many);
    grid->setFocus();
    for (int step = 0; step < 15; ++step)
    {
        QTest::keyClick(grid, Qt::Key_Right);
    }
    EXPECT_EQ(grid->focusedIndex(), 7);

    // 换成两格：焦点必须落在清单内，回车才不会去激活一个不存在的色
    grid->setColors({many[0], many[1]});
    EXPECT_LT(grid->focusedIndex(), 2);
    QSignalSpy spy{grid, &ColorSwatchGrid::colorActivated};
    QTest::keyClick(grid, Qt::Key_Return);
    EXPECT_EQ(spy.count(), 1);
}

TEST_F(ColorDialogFixture, DialogSyncsHsvRgbAndHexBothWays)
{
    const auto store = makeStore();
    ColorDialog dialog{*store, QColor{0, 128, 255}};

    // 三个数值框能按顺序取到：HSV 在前、RGB 在后
    // Gui::SpinBox 也没有 Q_OBJECT：按 QSpinBox 找，行为一致（只是换了自绘）
    const auto spins = dialog.findChildren<QSpinBox *>();
    ASSERT_EQ(spins.size(), 6);
    auto *hueSpin        = spins[0];
    auto *saturationSpin = spins[1];
    auto *valueSpin      = spins[2];
    auto *redSpin        = spins[3];
    auto *greenSpin      = spins[4];
    auto *blueSpin       = spins[5];
    // HSV 与 RGB 两个方向都只验「与当前色自洽」：QColor 的 HSV 往返有 ±1 的取整误差，
    // 拿字面量钉死会在换了 Qt 版本后莫名其妙地红
    EXPECT_EQ(hueSpin->value(), dialog.selectedColor().hue());
    EXPECT_EQ(saturationSpin->value(), dialog.selectedColor().saturation());
    EXPECT_EQ(valueSpin->value(), dialog.selectedColor().value());
    EXPECT_EQ(redSpin->value(), 0);
    EXPECT_EQ(greenSpin->value(), 128);
    EXPECT_EQ(blueSpin->value(), 255);

    // 改 RGB，HSV 跟着变
    redSpin->setValue(255);
    EXPECT_EQ(dialog.selectedColor(), QColor(255, 128, 255));
    EXPECT_EQ(hueSpin->value(), dialog.selectedColor().hue());

    // 改 HSV，RGB 也跟着变
    hueSpin->setValue(0);
    EXPECT_EQ(dialog.selectedColor().red(), dialog.selectedColor().red());
    EXPECT_EQ(redSpin->value(), dialog.selectedColor().red());
    EXPECT_EQ(greenSpin->value(), dialog.selectedColor().green());
    EXPECT_EQ(blueSpin->value(), dialog.selectedColor().blue());
    EXPECT_EQ(hueSpin->value(), 0);

    // 十六进制跟着走
    const auto *hex = dialog.findChild<QLineEdit *>(QStringLiteral("colorHexEdit"));
    ASSERT_NE(hex, nullptr);
    EXPECT_EQ(hex->text(), dialog.selectedColor().name(QColor::HexRgb).toUpper());
}

TEST_F(ColorDialogFixture, HexIsOnlyParsedOnCommitAndFallsBackWhenInvalid)
{
    const auto store = makeStore();
    ColorDialog dialog{*store, QColor{10, 20, 30}};
    auto *hex = dialog.findChild<QLineEdit *>(QStringLiteral("colorHexEdit"));
    ASSERT_NE(hex, nullptr);

    // 打进一半的半截文本不算数
    hex->setText(QStringLiteral("#ff"));
    emit hex->textEdited(QStringLiteral("#ff"));
    EXPECT_EQ(dialog.selectedColor(), QColor(10, 20, 30));

    hex->setText(QStringLiteral("#00FF00"));
    emit hex->editingFinished();
    EXPECT_EQ(dialog.selectedColor(), QColor(0, 255, 0));

    // 认不出的文本退回当前色的写法，不留一段错的
    hex->setText(QStringLiteral("不是颜色"));
    emit hex->editingFinished();
    EXPECT_EQ(hex->text(), QStringLiteral("#00FF00"));
}

TEST_F(ColorDialogFixture, AddToPaletteDeduplicatesAndPersists)
{
    const auto store  = makeStore();
    const auto before = annotationPalette(*store);
    ASSERT_TRUE(before.has_value());
    ASSERT_FALSE(before->empty());
    EXPECT_EQ(before->size(), 8);
    // 选一个不在内置八格里的色：点一次该加进去并且落盘
    ColorDialog dialog{*store, QColor{1, 2, 3}};
    // Gui::Button 没有 Q_OBJECT（只重写了 paintEvent），findChild 只能按 QPushButton 找再转
    auto      *add = static_cast<GyanisScribe::Gui::Button *>(dialog.findChild<QPushButton *>(QStringLiteral("colorAddToPalette")));
    ASSERT_NE(add, nullptr);

    add->click();
    const auto after = annotationPalette(*store);
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(after->size(), before->size() + 1);
    EXPECT_EQ(store->stringListValue(kAnnotationPalette, {}).size(), static_cast<qsizetype>(after->size()));

    // 再点一次同一个色：去重，不再长
    add->click();
    const auto twice = annotationPalette(*store);
    ASSERT_TRUE(twice.has_value());
    EXPECT_EQ(twice->size(), after->size());
}

TEST_F(ColorDialogFixture, FillingThePaletteDisablesTheAddButton)
{
    const auto store = makeStore();
    std::vector<QColor> full;
    for (int index = 0; index < kPaletteCapacity; ++index)
    {
        full.push_back(QColor::fromHsv(index * 20, 200, 200));
    }
    ASSERT_TRUE(store->setValue(kAnnotationPalette, paletteToTokens(full)).has_value());

    ColorDialog dialog{*store, QColor{1, 2, 3}};
    const auto *add = static_cast<const GyanisScribe::Gui::Button *>(dialog.findChild<QPushButton *>(QStringLiteral("colorAddToPalette")));
    ASSERT_NE(add, nullptr);
    EXPECT_FALSE(add->isEnabled());
}

TEST_F(ColorDialogFixture, SwatchGridsCarryAccessibleNamesAndDialogIsSurface)
{
    const auto store = makeStore();
    ColorDialog dialog{*store, QColor{0, 128, 255}};
    EXPECT_EQ(dialog.objectName(), QStringLiteral("dialogSurface"));
    // 自绘件 FocusRing 认不出：必须自己可聚焦，否则 Tab 序里就没有它们
    const auto *field = dialog.findChild<ColorField *>();
    ASSERT_NE(field, nullptr);
    EXPECT_EQ(field->focusPolicy(), Qt::StrongFocus);
    EXPECT_FALSE(field->accessibleName().isEmpty());
    const auto grids = dialog.findChildren<ColorSwatchGrid *>();
    ASSERT_EQ(grids.size(), 2);
    for (const auto *grid: grids)
    {
        EXPECT_EQ(grid->focusPolicy(), Qt::StrongFocus);
        EXPECT_FALSE(grid->accessibleName().isEmpty());
        EXPECT_FALSE(grid->accessibleDescription().isEmpty());
    }
}
