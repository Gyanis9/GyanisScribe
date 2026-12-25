#include "Gui/Pin/PinManager.h"

#include "Base/Logger.h"
#include "Base/Paths.h"
#include "Base/Text.h"
#include "Gui/Pin/PinWindow.h"
#include "Platform/IPlatformIntegration.h"
#include "Platform/WindowGeometry.h"
#include "Core/Settings/ISettingsStore.h"
#include "Core/Settings/SettingsKeys.h"

#include <QImage>
#include <QMimeData>
#include <QPoint>
#include <QUuid>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <iterator>
#include <utility>

namespace
{
    /// 布局用的贴图缓存目录：像素放这儿，配置里只留路径
    std::filesystem::path pinCacheDirectory()
    {
        return GyanisScribe::Base::Paths::cacheDirectory() / "Pins";
    }

    /// 缓存里的文件名按张序给：一次写整批时，时间戳名会撞在同一个毫秒上，剩下最后一张
    QString pinCacheFileName(const int index)
    {
        return QStringLiteral("pin-%1.png").arg(index);
    }

    /// 同目录临时文件名：整批写完后才换成正式名，写一半失败时旧缓存一张都不动
    QString pinCacheStagingFileName(const int index, const QString &token)
    {
        return QStringLiteral("pin-%1.%2.staging.png").arg(index).arg(token);
    }

    /// 旧的正式缓存让位时的同目录备份名：新文件全部落定后清掉，中途失败要拿它换回旧图
    QString pinCacheBackupFileName(const int index, const QString &token)
    {
        return QStringLiteral("pin-%1.%2.backup.png").arg(index).arg(token);
    }

    /// 只有 pin-<数字>.png 算本功能写下的正式缓存；临时名与备份名不归它管
    std::optional<int> pinCacheIndexFromFileName(const std::filesystem::path &file)
    {
        const QString name   = QString::fromStdString(file.filename().string());
        const QString prefix = QStringLiteral("pin-");
        const QString suffix = QStringLiteral(".png");
        if (!name.startsWith(prefix) || !name.endsWith(suffix) || name.size() <= prefix.size() + suffix.size())
        {
            return std::nullopt;
        }
        const QString digits = name.mid(prefix.size(), name.size() - prefix.size() - suffix.size());
        if (!std::ranges::all_of(digits, [](const QChar ch) { return ch >= QChar{u'0'} && ch <= QChar{u'9'}; }))
        {
            return std::nullopt;
        }
        bool      ok    = false;
        const int index = digits.toInt(&ok);
        return ok ? std::optional<int>{index} : std::nullopt;
    }

    /// 「另贴一张」的落点相对源贴图左上角的偏移，逻辑像素：完全叠住会让人以为没贴出来
    constexpr int kPinAgainOffset = 24;

    /// 一次整批保存里，一张贴图的新缓存与它替换旧缓存要用的位置
    struct PinCacheSlot
    {
        std::filesystem::path finalPath;   ///< 正式缓存路径，布局里记的就是它
        std::filesystem::path stagingPath; ///< 新写好的临时文件
        std::filesystem::path backupPath;  ///< 旧正式文件让位后的备份
        bool                  hasBackup = false; ///< 旧文件已经挪到备份位
        bool                  installed = false; ///< 新文件已经换到正式位
    };

    /// 缓存写失败的对外说法与贴图自己保存失败那一句一致，调用方只按 ErrorCode 分派
    std::unexpected<GyanisScribe::Base::Error> pinCacheSaveFailure(const std::filesystem::path &path)
    {
        return std::unexpected(GyanisScribe::Base::Error{GyanisScribe::Base::ErrorCode::FileWriteFailed,
                                                        GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("贴图保存失败：{}。请检查输出目录是否可写，或先将该贴图复制到剪贴板。"),
                                                                                     GyanisScribe::Base::Paths::toDisplayText(path).toStdString())});
    }

    /// 保存中途失败要把做过的事倒回去：新装的撤掉、备份换回正式位、临时文件清掉；每步失败只记日志，能退多少退多少
    void rollbackPinCacheSlots(std::vector<PinCacheSlot> &cacheSlots)
    {
        for (auto it = cacheSlots.rbegin(); it != cacheSlots.rend(); ++it)
        {
            std::error_code ignored;
            if (it->installed)
            {
                std::filesystem::remove(it->finalPath, ignored);
                if (ignored)
                {
                    GyanisScribe::Base::Logger::warning(std::format("贴图缓存回滚没撤掉新文件：{}（{}）", GyanisScribe::Base::Paths::toDisplayText(it->finalPath).toStdString(), ignored.message()));
                }
                it->installed = false;
            }
            if (it->hasBackup)
            {
                std::filesystem::rename(it->backupPath, it->finalPath, ignored);
                if (ignored)
                {
                    GyanisScribe::Base::Logger::warning(std::format("贴图缓存回滚没换回旧文件：{}（{}）", GyanisScribe::Base::Paths::toDisplayText(it->backupPath).toStdString(), ignored.message()));
                } else
                {
                    it->hasBackup = false;
                }
            }
            std::filesystem::remove(it->stagingPath, ignored);
        }
    }

} // namespace

namespace GyanisScribe::Gui
{

    PinManager::PinManager(Core::ISettingsStore &settings, Platform::IPlatformIntegration &integration, QObject *parent) :
        QObject(parent), m_settings(settings), m_integration(integration)
    {
    }

    PinManager::~PinManager()
    {
        closeAll();
    }

    Core::IPinWindow &PinManager::addPin(const QImage &image, const QPoint &globalTopLeft, const QString &animatedSource, const std::optional<QColor> &colorCard)
    {
        auto  pin = std::make_unique<PinWindow>(image, m_settings, m_integration);
        auto *raw = pin.get();
        // 动图来源接上：不是动图（或文件读不出）时窗口什么都不做，仍显示交进来的那一帧
        raw->setAnimatedSource(animatedSource);
        // 色卡原色：右键「改这一张的颜色…」据此出现（初值也是它）；不是色卡就什么也不记（这一档留空）
        raw->setColorCard(colorCard);

        // 窗口自己关掉了（Esc 或菜单里的关闭）就要从登记里摘掉，不然这里会留一个已析构的指针
        QObject::connect(raw, &PinWindow::closedByUser, this,
                         [this, raw]
                         {
                             // 选中集里按关闭＝整组一起关：先把范围抄下来再逐个摘（每摘一张名单都变一次）
                             for (auto *pin: pinsAffectedBy(*raw))
                             {
                                 forget(pin);
                             }
                         });
        // 销毁：走同一条摘除路，只是不抄那份像素——之后再也按不回来，这一档不参与整组动作
        QObject::connect(raw, &PinWindow::destroyRequested, this, [this, raw] { forget(raw, PinClosure::Destroyed); });
        // 识别请求逐张转发出去：贴图在外头拿不到，出口不收在这一层就没人能替它识别
        QObject::connect(raw, &PinWindow::ocrRequested, this, &PinManager::pinOcrRequested);
        // 取色同理：窗口只管「点到了哪一格」，复制到剪贴板与提示都是界面层的事
        QObject::connect(raw, &PinWindow::colorPicked, this, &PinManager::pinColorPicked);
        // 「另贴一张」也走这一层：新贴图摆在哪是管理器的账，窗口不该自己算第二个出口
        QObject::connect(raw, &PinWindow::pinAnotherRequested, this,
                         [this, raw](const QImage &image)
                         {
                             const auto at = raw->globalRect().topLeft() + QPoint{kPinAgainOffset, kPinAgainOffset};
                             emit       pinAnotherRequested(image, at);
                         });
        // 拖放同理：窗口只报「谁被拖到了哪」，渲染与建帖是界面层的事（载荷指针当场有效，直接转发）
        QObject::connect(raw, &PinWindow::dropRequested, this, &PinManager::pinDropRequested);
        // 整组「批量保存」收在这一层：谁在选中集里只有这里知道，而存哪、叫什么名借每张自己的出口
        QObject::connect(raw, &PinWindow::batchSaveRequested, this,
                         [this, raw]
                         {
                             const auto report = saveSelectedPins(*raw);
                             emit       pinBatchSaveReported(report);
                         });
        // `Ctrl+V` 换内容同理：剪贴板在这一层之外，只把「第几张按了」报出去，序号是界面层认人的凭据
        QObject::connect(raw, &PinWindow::clipboardReplaceRequested, this,
                         [this, raw]
                         {
                             const auto found = std::ranges::find_if(m_pins, [raw](const auto &held) { return held.get() == raw; });
                             if (found == m_pins.end())
                             {
                                 return; // 与分组那条同一个道理：对象已不在册时这一击没有可替换的东西
                             }
                             emit pinClipboardReplaceRequested(static_cast<int>(found - m_pins.begin()));
                         });
        // `F5` 与右键「刷新这一张」同理：抓屏的口子在这一层之外，只把「第几张要重抓」报出去
        QObject::connect(raw, &PinWindow::refreshRequested, this,
                         [this, raw]
                         {
                             const auto found = std::ranges::find_if(m_pins, [raw](const auto &held) { return held.get() == raw; });
                             if (found == m_pins.end())
                             {
                                 return; // 已经不在册的那一张没有可重抓的东西
                             }
                             emit pinRefreshRequested(static_cast<int>(found - m_pins.begin()));
                         });
        // `Ctrl+A` 全选：谁在屏上是这一层的账，窗口只报意图
        QObject::connect(raw, &PinWindow::selectAllRequested, this, &PinManager::selectAllVisiblePins);
        // 对齐参照的口径：桌上其他贴图的矩形 + 屏上别的程序窗口，起笔时取一次快照（见 PinWindow::setSnapCandidateProvider）
        raw->setSnapCandidateProvider(
                [this, raw]
                {
                    std::vector<QRect> rects;
                    for (const auto &held: m_pins)
                    {
                        // 自己不参与：拿自己的边吸自己只会原地不动，白算一遍
                        if (held == nullptr || held.get() == raw || held->isConcealed())
                        {
                            continue;
                        }
                        rects.push_back(held->globalRect());
                    }
                    if (const auto windows = m_integration.screenWindows(); windows)
                    {
                        for (const auto &window: *windows)
                        {
                            if (!window.logicalGlobal.isEmpty())
                            {
                                rects.push_back(window.logicalGlobal);
                            }
                        }
                    }
                    return rects;
                });
        // 分组改动只接意图、由管理器落账：哪张在哪组是这一层的账，窗口自己改会与管理器各记一半
        QObject::connect(raw, &PinWindow::moveToGroupRequested, this,
                         [this, raw](int group)
                         {
                             const auto found = std::ranges::find_if(m_pins, [raw](const auto &held) { return held.get() == raw; });
                             if (found == m_pins.end())
                             {
                                 return; // 菜单还开着时那张已被关掉：这一击没有可落账的对象
                             }
                             if (const auto moved = movePinToGroup(static_cast<int>(found - m_pins.begin()), group); !moved)
                             {
                                 Base::Logger::warning(moved.error().message);
                             }
                         });
        // 改名与删组同理：窗口收用户敲的那一串与那一下意图，名字表、谁在哪一组、显隐都在这层落账
        QObject::connect(raw, &PinWindow::renameGroupRequested, this,
                         [this, raw](const int group, const QString &name)
                         {
                             // 菜单还开着时那张可能已被关掉：这一击没有可落账的对象（与「移动到分组」同一道闸门）
                             if (std::ranges::find_if(m_pins, [raw](const auto &held) { return held.get() == raw; }) == m_pins.end())
                             {
                                 return;
                             }
                             if (const auto renamed = renameGroup(group, name); !renamed)
                             {
                                 Base::Logger::warning(renamed.error().message);
                                 emit pinMessageForUser(QString::fromStdString(renamed.error().message));
                             }
                         });
        QObject::connect(raw, &PinWindow::deleteGroupRequested, this,
                         [this, raw](const int group)
                         {
                             if (std::ranges::find_if(m_pins, [raw](const auto &held) { return held.get() == raw; }) == m_pins.end())
                             {
                                 return;
                             }
                             if (const auto deleted = deleteGroup(group); !deleted)
                             {
                                 Base::Logger::warning(deleted.error().message);
                                 emit pinMessageForUser(QString::fromStdString(deleted.error().message));
                             }
                         });

        // 多选：切选与清空都是这一层的账；拖动与缩放只叫其余的几张跟着动（发起的那张自己已经动过）
        // Solo：只接意图，「谁在屏上」由 applyGroupVisibility 那一条判据统一算
        QObject::connect(raw, &PinWindow::soloRequested, this, [this, raw](const bool solo) { setPinSolo(*raw, solo); });
        QObject::connect(raw, &PinWindow::selectionToggleRequested, this, [this, raw] { togglePinSelection(*raw); });
        QObject::connect(raw, &PinWindow::clearSelectionRequested, this, [this] { clearPinSelection(); });
        QObject::connect(raw, &PinWindow::draggedWithSelection, this,
                         [this, raw](const QPoint &delta)
                         {
                             for (auto *pin: pinsAffectedBy(*raw))
                             {
                                 if (pin != raw)
                                 {
                                     pin->move(pin->pos() + delta);
                                 }
                             }
                         });
        QObject::connect(raw, &PinWindow::scaledWithSelection, this,
                         [this, raw](const double factor)
                         {
                             for (auto *pin: pinsAffectedBy(*raw))
                             {
                                 if (pin != raw)
                                 {
                                     pin->setScale(pin->scale() * factor);
                                 }
                             }
                         });
        QObject::connect(raw, &PinWindow::batchActionRequested, this,
                         [this, raw](const PinBatchAction action, const bool value)
                         {
                             for (auto *pin: pinsAffectedBy(*raw))
                             {
                                 if (pin != raw)
                                 {
                                     applyPinBatchAction(*pin, action, value);
                                 }
                             }
                         });

        // 新贴图落在当前显示的那一组：它在别的组里会一贴出来就看不见，最容易被当成贴图坏了
        raw->setGroup(m_activeGroup);

        // 新贴图自己该看得见：Solo 与全局收起都跟着落掉（否则它一贴出来就被挡在屏外，
        // 用户以为新贴的图丢了）。「收起全部」只在内存里落，下一次 saveLayout 才写盘
        m_solo = nullptr;
        publishSolo();
        m_allConcealed = false;

        // 保存/复制为文件失败的原因由这一条统一交出去，界面层接 pinMessageForUser
        QObject::connect(raw, &PinWindow::saveFailed, this, &PinManager::pinMessageForUser);

        m_pins.push_back(std::move(pin));
        m_pins.back()->move(globalTopLeft);
        m_pins.back()->show();
        applyGroupVisibility();
        emit pinCountChanged(count());
        return *raw;
    }

    int PinManager::count() const noexcept
    {
        return static_cast<int>(m_pins.size());
    }

    Core::IPinWindow *PinManager::pinAt(int index) const
    {
        if (index < 0 || index >= static_cast<int>(m_pins.size()))
        {
            return nullptr;
        }
        return m_pins[static_cast<std::size_t>(index)].get();
    }

    void PinManager::failNextPinSaveAtForTesting(const int index) noexcept
    {
        m_failSaveAtIndexForTesting = index;
    }

    Base::Expected<void> PinManager::saveLayout()
    {
        const auto directory = pinCacheDirectory();
        if (const auto ensured = Base::Paths::ensureDirectory(directory); !ensured)
        {
            return std::unexpected(ensured.error());
        }

        // 失败注入只生效一次：下一次保存照常走
        const int failAtIndex = std::exchange(m_failSaveAtIndexForTesting, -1);
        const QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
        std::vector<PinCacheSlot> cacheSlots;
        cacheSlots.reserve(static_cast<std::size_t>(count()));
        QVector<Core::PinState> states;
        states.reserve(count());

        // 先把每张新图写成同目录临时文件：旧缓存一张都不动，写第 k 张失败时旧桌面原样留着
        for (int index = 0; index < count(); ++index)
        {
            auto *pin = pinAt(index);
            if (pin == nullptr)
            {
                rollbackPinCacheSlots(cacheSlots);
                return std::unexpected(Base::Error{Base::ErrorCode::InternalError, Base::uiTextUtf8("贴图登记册里有一格是空的")});
            }
            const QString stagingName = pinCacheStagingFileName(index, token);
            PinCacheSlot slot{directory / Base::Paths::fromDisplayText(pinCacheFileName(index)), directory / Base::Paths::fromDisplayText(stagingName),
                              directory / Base::Paths::fromDisplayText(pinCacheBackupFileName(index, token))};
            if (index == failAtIndex)
            {
                rollbackPinCacheSlots(cacheSlots);
                return pinCacheSaveFailure(slot.finalPath);
            }
            // 恢复用的那一份永远是 PNG 且交给 Qt 默认质量：设置里的格式只管「用户按保存」那一路，
            // 拿有损档存恢复数据会让桌面每次重启都糊一点，而没人要求过这种事
            const auto saved = pin->saveToFile(directory, stagingName, -1);
            if (!saved)
            {
                // 这一张可能已经留下半截临时文件，一并交给回滚清掉；正式缓存与配置都还没碰过
                cacheSlots.push_back(slot);
                rollbackPinCacheSlots(cacheSlots);
                return std::unexpected(saved.error());
            }
            auto state = pin->state();
            state.imageFile = Base::Paths::toDisplayText(slot.finalPath);
            states.push_back(state);
            cacheSlots.push_back(slot);
        }

        // 新文件全部写成了才换正式名：旧的先让到同目录备份位，换到一半出错就拿备份换回来
        for (auto &slot: cacheSlots)
        {
            std::error_code error;
            const bool finalExists = std::filesystem::exists(slot.finalPath, error);
            if (error)
            {
                rollbackPinCacheSlots(cacheSlots);
                return pinCacheSaveFailure(slot.finalPath);
            }
            if (finalExists)
            {
                std::filesystem::rename(slot.finalPath, slot.backupPath, error);
                if (error)
                {
                    rollbackPinCacheSlots(cacheSlots);
                    return pinCacheSaveFailure(slot.finalPath);
                }
                slot.hasBackup = true;
            }
            std::filesystem::rename(slot.stagingPath, slot.finalPath, error);
            if (error)
            {
                rollbackPinCacheSlots(cacheSlots);
                return pinCacheSaveFailure(slot.finalPath);
            }
            slot.installed = true;
        }

        // 配置这四项是一桌桌面的凭据：写之前先抄旧值，任何一项写不进去都连文件带配置一起退回去
        constexpr std::array<std::string_view, 4> configKeys{Core::kPinLayout, Core::kPinActiveGroup, Core::kPinGroupNames, Core::kPinAllConcealed};
        const QStringList existingKeys = m_settings.allKeys();
        std::array<bool, configKeys.size()> hadPrevious{};
        std::array<QVariant, configKeys.size()> previousValues{};
        for (std::size_t i = 0; i < configKeys.size(); ++i)
        {
            const std::string_view key = configKeys[i];
            hadPrevious[i] = existingKeys.contains(QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size())));
            if (!hadPrevious[i])
            {
                continue;
            }
            switch (i)
            {
            case 0: previousValues[i] = m_settings.stringValue(key, QString()); break;
            case 1: previousValues[i] = m_settings.intValue(key, Core::kFirstPinGroup); break;
            case 2: previousValues[i] = m_settings.stringValue(key, QString()); break;
            default: previousValues[i] = m_settings.boolValue(key, false); break;
            }
        }

        std::size_t writtenConfigs = 0;
        const auto failConfig = [&](const Base::Error &error) -> Base::Expected<void>
        {
            // 只写回已经动过的项：还没写的项仍是旧值
            for (std::size_t i = writtenConfigs; i-- > 0;)
            {
                const std::string_view key = configKeys[i];
                const auto restored = hadPrevious[i] ? m_settings.setValue(key, previousValues[i]) : m_settings.setValue(key, QVariant{});
                if (!restored)
                {
                    Base::Logger::warning(std::format("贴图布局回滚没写回配置项 {}：{}", std::string(key), restored.error().message));
                }
            }
            rollbackPinCacheSlots(cacheSlots);
            return std::unexpected(error);
        };
        if (const auto written = Core::saveLayout(m_settings, states); !written)
        {
            return failConfig(written.error());
        }
        ++writtenConfigs;
        // 活动组跟着布局一起记：不记的话重启后停在第一组，别的组里的贴图就像丢了
        if (const auto grouped = m_settings.setValue(Core::kPinActiveGroup, m_activeGroup); !grouped)
        {
            return failConfig(grouped.error());
        }
        ++writtenConfigs;
        // 名字表也在这一步落盘：某一组清空时被挤掉的那些名字要跟着一起留下，
        // 否则下次启动会读回一堆挂在空壳组上的标签
        if (const auto named = Core::saveGroupNames(m_settings, m_groupNames); !named)
        {
            return failConfig(named.error());
        }
        ++writtenConfigs;
        // 「收起全部」那一档也记：退出时收着一整桌，回来还是收着（托盘那句「摆回全部贴图」是出口）
        if (const auto concealed = m_settings.setValue(Core::kPinAllConcealed, m_allConcealed); !concealed)
        {
            return failConfig(concealed.error());
        }

        // 到这里新布局才算落定：清掉让过位的备份，再清张数变少后布局指不到的旧缓存
        for (const auto &slot: cacheSlots)
        {
            if (!slot.hasBackup)
            {
                continue;
            }
            std::error_code ignored;
            std::filesystem::remove(slot.backupPath, ignored);
            if (ignored)
            {
                Base::Logger::warning(std::format("贴图缓存备份没清掉：{}（{}）", Base::Paths::toDisplayText(slot.backupPath).toStdString(), ignored.message()));
            }
        }
        const int kept = count();
        std::error_code iterated;
        for (const auto &entry: std::filesystem::directory_iterator(directory, std::filesystem::directory_options::skip_permission_denied, iterated))
        {
            const auto staleIndex = pinCacheIndexFromFileName(entry.path());
            if (!staleIndex || *staleIndex < kept)
            {
                continue;
            }
            std::error_code ignored;
            std::filesystem::remove(entry.path(), ignored);
            if (ignored)
            {
                Base::Logger::warning(std::format("贴图旧缓存没清掉：{}（{}）", Base::Paths::toDisplayText(entry.path()).toStdString(), ignored.message()));
            }
        }
        if (iterated)
        {
            Base::Logger::warning(std::format("贴图缓存目录没扫完：{}（{}）", Base::Paths::toDisplayText(directory).toStdString(), iterated.message()));
        }
        return {};
    }


    Base::Expected<int> PinManager::restoreLayout()
    {
        // 名字先读：一份坏掉的布局不该把名字表也带成「什么都没起过名字」，那一桌的标签会集体消失
        if (const auto names = Core::loadGroupNames(m_settings); names)
        {
            m_groupNames = *names;
        } else
        {
            // 名字只是标签：坏记录报一条中文原因后按「都没起过名字」继续摆这一桌，
            // 为了一个标签把这桌还留着位置的贴图全放弃恢复不值得
            Base::Logger::warning(names.error().message);
            m_groupNames.clear();
        }

        const auto loaded = Core::loadLayout(m_settings);
        if (!loaded)
        {
            return std::unexpected(loaded.error());
        }

        // 活动组先落定再摆图：addPin 把新贴图挂在活动组上，晚落定会让这一批全挤进第一组；
        // 「收起全部」那一档同样先读回来，最后那一次 applyGroupVisibility 才会把整桌收着
        m_activeGroup  = m_settings.intValue(Core::kPinActiveGroup, Core::kFirstPinGroup);
        m_allConcealed = m_settings.boolValue(Core::kPinAllConcealed, false);

        // addPin 会把「收起全部」清掉（新贴一张应当可见）：恢复这一批时它只负责摆图，
        // 整桌收起态留到循环后还原，由最后那次 applyGroupVisibility 一并生效
        const bool restoredConcealed = m_allConcealed;

        int restored = 0;
        for (const auto &state: *loaded)
        {
            QImage image;
            if (!image.load(state.imageFile))
            {
                // 图被用户删掉了：少摆一张是他自己的结果，不该因此把还在的那几张也放弃还原
                Base::Logger::warning(std::format("贴图恢复跳过一张：{} 读不出图来。布局里的几何也一并丢了", state.imageFile.toStdString()));
                continue;
            }

            auto &pin = addPin(image, state.position, state.sourceFile, state.colorCardHex.isEmpty() ? std::nullopt : std::optional<QColor>{QColor{state.colorCardHex}});
            pin.setScale(state.scale);
            pin.setRotationDegrees(state.rotationDegrees);
            pin.setOpacityLevel(state.opacity);
            pin.setAlwaysOnTop(state.alwaysOnTop);
            m_pins.back()->setGroup(state.group);

            // 穿透这一格在没这能力的平台上会回错：记一条日志按「不穿透」继续摆，
            // 不为一张贴图的一个开关把整次恢复放弃掉
            if (const auto through = pin.setMouseThrough(state.mouseThrough); !through)
            {
                Base::Logger::warning(std::format("贴图恢复时设穿透没成：{}", through.error().message));
            }
            // 透明区这一档不需要平台能力，直接退回去：重启前是棋盘，回来还是棋盘
            pin.setTransparentBackdrop(state.transparentBackdrop);

            // 位置排在几何参数之后：缩放与旋转都绕着图片中心重排，窗口左上会跟着挪，
            // 先摆位置再改尺寸就等于把记下来的那个点当成了「参数生效前」的位置
            m_pins.back()->move(state.position);
            // 贴边那两张的左上角在屏外：位置落定之后按边与收起档把窗口重新摆回条带上
            if (state.edgeDock != Core::ScreenEdge::None)
            {
                pin.restoreDockState(state.edgeDock, state.dockCollapsed);
            }
            ++restored;
        }

        // 记下的活动组可能已经没有贴图了（那一组的图被删了）：回落到第一组并把显隐重算一遍，
        // 否则恢复出来是一张都看不见，用户以为贴图全丢了
        m_allConcealed = restoredConcealed;
        normalizeActiveGroup();
        applyGroupVisibility();
        return restored;
    }

    int PinManager::clearMouseThrough()
    {
        // 只动在穿透的那几张：没在穿透的调一次 setMouseThrough(false) 是空转，
        // 而在没这能力的平台上那一次调用会回错，计数就假了
        auto restored = 0;
        for (const auto &pin: m_pins)
        {
            if (pin == nullptr || !pin->isMouseThrough())
            {
                continue;
            }
            if (const auto result = pin->setMouseThrough(false); result)
            {
                ++restored;
            } else
            {
                Base::Logger::warning(std::format("有一张贴图的穿透没取消掉：{}", result.error().message));
            }
        }
        return restored;
    }

    int PinManager::visiblePinCount() const
    {
        auto visible = 0;
        for (const auto &pin: m_pins)
        {
            // 空位是窗口自己析构后被摘掉的痕迹：那种张既看不见也不该计数
            if (pin != nullptr && !pin->isConcealed())
            {
                ++visible;
            }
        }
        return visible;
    }

    bool PinManager::hasActiveInlineMode() const
    {
        for (const auto &pin: m_pins)
        {
            // 收起的窗口不进任何交互态（hideEvent 已收尾），也不该算作占用桌面
            if (pin != nullptr && !pin->isConcealed() && (pin->isAnnotating() || pin->isCropping() || pin->isColorPickMode()))
            {
                return true;
            }
        }
        return false;
    }

    int PinManager::setAllPinsConcealed(const bool concealed)
    {
        m_allConcealed = concealed;
        // 整桌收起时清掉选择与 Solo：选着一张看不见的贴图、或让一张在整桌收起后还留在屏上，都不对
        clearPinSelection();
        m_solo = nullptr;
        publishSolo();
        return applyGroupVisibility();
    }

    int PinManager::selectedPinCount() const noexcept
    {
        return static_cast<int>(std::ranges::count_if(m_pins, [](const auto &pin) { return pin->isSelected(); }));
    }

    void PinManager::togglePinSelection(PinWindow &pin)
    {
        pin.setSelected(!pin.isSelected());
        publishSelection();
    }

    void PinManager::clearPinSelection()
    {
        for (auto &pin: m_pins)
        {
            pin->setSelected(false);
        }
        publishSelection();
    }

    void PinManager::selectAllVisiblePins()
    {
        // 只挑在桌上的：收着的与在别组的都不算——整组动作落到看不见的东西上，比没生效更难解释
        for (auto &pin: m_pins)
        {
            if (pin && !pin->isConcealed())
            {
                pin->setSelected(true);
            }
        }
        publishSelection();
    }

    PinBatchSaveReport PinManager::saveSelectedPins(PinWindow &source)
    {
        PinBatchSaveReport report;
        for (auto *pin: pinsAffectedBy(source))
        {
            // 逐张借那个出口：目录、命名模板与装饰都在贴图自己那儿，批量这一路只负责「谁要存」
            const auto saved = pin->saveWithDefaultName();
            if (saved)
            {
                ++report.saved;
                continue;
            }
            ++report.failed;
            // 只留第一条原因：整组通常撞同一个坑（目录不能写、格式那格存坏了），
            // 逐条报会把一句能行动的提示淹在 N 行重复里——剩下的记在日志里
            if (report.reason.isEmpty())
            {
                report.reason = QString::fromStdString(saved.error().message);
            }
            Base::Logger::warning(saved.error().message);
        }
        return report;
    }

    bool PinManager::pinIsSolo(const PinWindow &pin) const noexcept
    {
        return m_solo == &pin;
    }

    void PinManager::setPinSolo(PinWindow &pin, const bool solo)
    {
        PinWindow *target = solo ? &pin : nullptr;
        if (m_solo == target)
        {
            return;
        }

        m_solo = target;
        // 只看这一张时，选中集里的其余几张已经不在屏上：清掉，免得后面的整组动作落到看不见的东西上
        clearPinSelection();
        publishSolo();
        applyGroupVisibility();
    }

    void PinManager::publishSolo()
    {
        for (auto &pin: m_pins)
        {
            pin->setSoloState(pin.get() == m_solo);
        }
    }

    std::vector<PinWindow *> PinManager::pinsAffectedBy(PinWindow &source) const
    {
        if (source.isSelected() && selectedPinCount() > 1)
        {
            std::vector<PinWindow *> affected;
            for (auto &pin: m_pins)
            {
                if (pin->isSelected())
                {
                    affected.push_back(pin.get());
                }
            }
            return affected;
        }
        return {&source};
    }

    void PinManager::publishSelection()
    {
        const auto count = selectedPinCount();
        for (auto &pin: m_pins)
        {
            pin->setSelectionCount(count);
        }
    }

    int PinManager::activeGroup() const noexcept
    {
        return m_activeGroup;
    }

    QVector<int> PinManager::groupsInUse() const
    {
        QVector<int> groups;
        for (const auto &pin: m_pins)
        {
            if (pin == nullptr || groups.contains(pin->group()))
            {
                continue;
            }
            groups.append(pin->group());
        }
        std::ranges::sort(groups);
        return groups;
    }

    Base::Expected<int> PinManager::switchToNextGroup()
    {
        const auto groups = groupsInUse();
        if (groups.size() < 2)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("当前只有 1 个贴图分组，没有可切换的下一组。"
                                                                                                                "请在贴图的右键菜单中选择「移动到分组 → 新建分组」以增加分组。")});
        }

        // 活动组不在册（刚被关掉最后一张）时从第一组接着走：indexOf 给 -1，加一取模正好落回 0
        // 顺序现读而不是启动时抄一份：设置页改了这一格，下一次按键就该照新的走，不必重启
        const auto stored = m_settings.stringListValue(Core::kPinGroupRotationOrder, {});
        const auto parsed = Core::parseGroupRotation(stored);
        if (!parsed)
        {
            // 名单坏了不放弃切组：报一句原因，按组号升序继续走，键盘上的切组不该被一格填歪的配置卡死
            Base::Logger::warning(parsed.error().message);
        }
        const auto cycle = Core::rotationCycle(parsed.value_or(QVector<int>{}), groups);

        const auto current = cycle.indexOf(m_activeGroup);
        m_activeGroup      = cycle[(current + 1) % cycle.size()];
        // 换组换的是一桌人：留着的选中集与「只看这一张」都会指向看不见的那几张，先清掉
        clearPinSelection();
        m_solo = nullptr;
        publishSolo();
        applyGroupVisibility();
        return m_activeGroup;
    }

    Base::Expected<void> PinManager::movePinToGroup(const int index, const int group)
    {
        if (index < 0 || index >= count() || m_pins[static_cast<std::size_t>(index)] == nullptr)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("未找到要移动的贴图（索引 {}）。请重新在贴图上打开右键菜单。"), index)});
        }

        const int clamped = group < Core::kFirstPinGroup ? Core::kFirstPinGroup : group;
        m_pins[static_cast<std::size_t>(index)]->setGroup(clamped);

        // 移出当前组的当场收起、留在当前组的照旧显示：一次调用把显隐与菜单里的分组清单都重算
        normalizeActiveGroup();
        applyGroupVisibility();
        emit pinMovedToGroup(clamped);
        return {};
    }

    Base::Expected<void> PinManager::replacePinContent(const int index, const QImage &image, const std::optional<QColor> &colorCard)
    {
        if (index < 0 || index >= count() || m_pins[static_cast<std::size_t>(index)] == nullptr)
        {
            return std::unexpected(
                    Base::Error{Base::ErrorCode::InvalidArgument,
                                GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("未找到要替换内容的贴图（索引 {}）。请在仍显示的贴图上按 Ctrl+V。"), index)});
        }

        auto &pin = *m_pins[static_cast<std::size_t>(index)];
        // 动图不换：下一帧一到，换来的那份静态像素就被盖回去了——与「动图不能标注/不能裁剪」同一道闸门
        if (pin.isAnimated())
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument,
                                               GyanisScribe::Base::uiTextUtf8("动图不支持替换内容：替换后的内容会被下一帧覆盖。请先保存为静态图片，再贴出该图片进行替换。")});
        }

        // 摆位、缩放与角度都不动：这一条只换「这张图」，替换前后用户看到的还是桌上同一个位置
        pin.replaceContent(image);
        // 色卡身份跟着新内容走：换成颜色写法就记下那个色，换成照片/文本就把这一档摘掉——留着旧的原色
        // 会让「改这一张的颜色…」出现在一张照片上，点下去还会把照片换成色卡
        pin.setColorCard(colorCard);
        return {};
    }

    Base::Expected<QRect> PinManager::pinRefreshTarget(const int index) const
    {
        if (index < 0 || index >= count() || m_pins[static_cast<std::size_t>(index)] == nullptr)
        {
            return std::unexpected(
                    Base::Error{Base::ErrorCode::InvalidArgument,
                                GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("未找到要刷新的贴图（索引 {}）。请在仍显示的贴图上按 F5。"), index)});
        }

        auto &pin = *m_pins[static_cast<std::size_t>(index)];
        if (pin.isThumbnailMode())
        {
            return std::unexpected(
                    Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("缩略图模式下不支持刷新：缩略图方块覆盖的屏幕区域与该贴图不对应。请按 T 恢复原始大小后再刷新。")});
        }
        if (pin.isAnimated())
        {
            // 与「动图不能替换内容」「动图不能裁剪」同一道闸门：重抓回来的是一张静态像素，下一帧一到就盖回去了
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument,
                                               GyanisScribe::Base::uiTextUtf8("动图不支持刷新：替换后的画面会被下一帧覆盖。如需观察实时画面，请先保存为静态图片后再贴出。")});
        }
        return pin.imageGlobalRect();
    }

    Base::Expected<Base::CapturedImage> PinManager::grabWithPinHidden(const int index, const std::function<Base::Expected<Base::CapturedImage>()> &grab)
    {
        auto *pin = index >= 0 && index < count() ? m_pins[static_cast<std::size_t>(index)].get() : nullptr;
        if (pin == nullptr)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("未找到需要临时隐藏后截取屏幕的贴图（索引 {}）。"), index)});
        }

        // 贴图压在普通窗口之上：不藏就会抓到「贴图的自己」，从第二次刷新起画面就冻在第一帧上。
        // 藏与摆回收进同一个函数，是为了让「抓失败」「屏幕没了」这些提前返回的路径也不会把那张图留在桌上不见
        pin->setTemporarilyHidden(true);
        auto result = grab();
        pin->setTemporarilyHidden(false);
        return result;
    }

    void PinManager::normalizeActiveGroup()
    {
        const auto groups = groupsInUse();
        // 名字跟着「这一组还有人在用」走：组空了名字还留着，切组就会停在一个看不见的组上，
        // 与「不留空壳组」那条规矩正好相反
        for (auto iterator = m_groupNames.begin(); iterator != m_groupNames.end();)
        {
            iterator = groups.contains(iterator.key()) ? std::next(iterator) : m_groupNames.erase(iterator);
        }

        if (groups.isEmpty())
        {
            m_activeGroup = Core::kFirstPinGroup;
            return;
        }
        if (!groups.contains(m_activeGroup))
        {
            // 活动组的最后一张被关掉了：回落到第一组，否则桌上是一张都看不见，用户不知道去哪找
            m_activeGroup = groups.front();
        }
    }

    QString PinManager::groupName(const int group) const
    {
        return m_groupNames.value(group);
    }

    Base::Expected<void> PinManager::renameGroup(const int group, const QString &name)
    {
        if (group < Core::kFirstPinGroup)
        {
            return std::unexpected(Base::Error{
                    Base::ErrorCode::InvalidArgument,
                    GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("分组编号无效：{}。分组编号从 {} 开始，请在贴图的右键菜单中操作。"), group, Core::kFirstPinGroup)});
        }

        // 先记下旧名字：写盘失败时内存要原样退回去，否则菜单与磁盘各说一套
        const bool hadOldName = m_groupNames.contains(group);
        const QString oldName = m_groupNames.value(group);

        // 空名就是取消命名：表里不留空值，界面对没名字的组一律显示「分组 N」
        const auto trimmed = name.trimmed();
        if (trimmed.isEmpty())
        {
            m_groupNames.remove(group);
        } else
        {
            m_groupNames.insert(group, trimmed);
        }

        if (const auto saved = Core::saveGroupNames(m_settings, m_groupNames); !saved)
        {
            if (hadOldName)
            {
                m_groupNames.insert(group, oldName);
            } else
            {
                m_groupNames.remove(group);
            }
            return saved;
        }
        // 菜单里那些标签读的是窗口手里的那份名字表，落账之后要重推一次才会当场改口
        applyGroupVisibility();
        emit pinGroupRenamed(group, trimmed);
        return {};
    }

    Base::Expected<int> PinManager::deleteGroup(const int group)
    {
        if (group == Core::kFirstPinGroup)
        {
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument, GyanisScribe::Base::uiTextUtf8("第一组用于接收其他分组删除后并入的贴图，无法删除。"
                                                                                                                "如需将贴图移出第一组，请使用「移动到分组」。")});
        }

        const bool hadOldName = m_groupNames.contains(group);
        const QString oldName = m_groupNames.value(group);

        std::vector<PinWindow *> movedPins;
        for (auto &pin: m_pins)
        {
            if (pin != nullptr && pin->group() == group)
            {
                // 并回第一组而不是扔掉：删一组要清的是「这一组」这个标签，不是上面摆着的图
                pin->setGroup(Core::kFirstPinGroup);
                movedPins.push_back(pin.get());
            }
        }
        m_groupNames.remove(group);

        if (const auto saved = Core::saveGroupNames(m_settings, m_groupNames); !saved)
        {
            // 落账失败：把刚并回第一组的那些贴图放回原组，名字也还原，再交回原因（不改显隐、不发成功信号）
            for (auto *pin: movedPins)
            {
                pin->setGroup(group);
            }
            if (hadOldName)
            {
                m_groupNames.insert(group, oldName);
            }
            return std::unexpected(saved.error());
        }
        const auto moved = static_cast<int>(movedPins.size());
        normalizeActiveGroup();
        applyGroupVisibility();
        emit pinGroupDeleted(group, moved);
        return moved;
    }

    QVector<PinGroupSummary> PinManager::groupSummaries() const
    {
        QVector<PinGroupSummary> summaries;
        for (const auto group: groupsInUse())
        {
            auto count = 0;
            for (const auto &pin: m_pins)
            {
                if (pin != nullptr && pin->group() == group)
                {
                    ++count;
                }
            }
            summaries.append(PinGroupSummary{group, m_groupNames.value(group), count, group == m_activeGroup});
        }
        return summaries;
    }

    Base::Expected<int> PinManager::showGroup(const int group)
    {
        if (!groupsInUse().contains(group))
        {
            // 不说「已经切过去」：切到一个没人的一组等于把整桌收空，用户找不到那几张图
            return std::unexpected(Base::Error{Base::ErrorCode::InvalidArgument,
                                               GyanisScribe::Base::uiFormat(GyanisScribe::Base::uiTextUtf8("第 {} 组当前没有贴图，无法显示该分组。"
                                                                                                           "如需移入贴图，请在贴图的右键菜单中选择「移动到分组」。"),
                                                                            group)});
        }
        if (group == m_activeGroup)
        {
            // 已经是这一组就不重算：重复 hide()/show() 会让窗口自己闪一下，清选中也会把用户刚挑的那几张弄丢
            return m_activeGroup;
        }
        m_activeGroup = group;
        // 换组换的是一桌人：留着的选中集与「只看这一张」都会指向看不见的那几张，先清掉
        clearPinSelection();
        m_solo = nullptr;
        publishSolo();
        applyGroupVisibility();
        return m_activeGroup;
    }

    int PinManager::closeGroup(const int group)
    {
        // 先整份挑出来再收尾：窗口关的时候会回调 forget，边遍历边 erase 会跳过下一张
        std::vector<std::unique_ptr<PinWindow>> pending;
        std::vector<std::unique_ptr<PinWindow>> kept;
        kept.reserve(m_pins.size());
        for (auto &pin: m_pins)
        {
            if (pin != nullptr && pin->group() == group)
            {
                pending.push_back(std::move(pin));
            } else
            {
                kept.push_back(std::move(pin));
            }
        }
        m_pins = std::move(kept);

        // 关掉的若是 Solo 的主角，这一档先落掉：主角马上不在册，留着它会让其余几张被判成「不该露脸」，
        // 而那个指针在 pending 析构之后就悬空了，之后也没有哪条路会再来清它
        if (m_solo != nullptr && std::ranges::any_of(pending, [this](const auto &pin) { return pin.get() == m_solo; }))
        {
            m_solo = nullptr;
            publishSolo();
        }

        for (auto &pin: pending)
        {
            // 走的也是「关闭」那一档：这些像素还按得回来，与销毁不是一回事
            recordClosedPin(*pin);
            pin->close();
        }
        if (pending.empty())
        {
            return 0;
        }
        normalizeActiveGroup();
        applyGroupVisibility();
        // 选中集里被关掉的几张已经不在册：剩下那些手里的张数读数要跟着改
        publishSelection();
        emit pinCountChanged(count());
        return static_cast<int>(pending.size());
    }

    int PinManager::applyGroupVisibility()
    {
        const auto groups  = groupsInUse();
        auto       changed = 0;
        bool       selectionCleared = false;
        for (const auto &pin: m_pins)
        {
            if (pin == nullptr)
            {
                continue;
            }
            pin->setGroupChoices(groups);
            // 名字与清单一起推：菜单里那一行既要组号也要名字，分两次推就会有一拍是新组号配旧名字
            pin->setGroupNames(m_groupNames);

            // 显隐的唯一判据：整桌收起 > Solo > 分组。Solo 开着时不看分组——「只看这一张」就是只看这一张
            const bool concealed = m_allConcealed || (m_solo != nullptr ? pin.get() != m_solo : pin->group() != m_activeGroup);
            // 已经是那一档的不动：重复 hide()/show() 会让窗口自己闪一下
            if (pin->isConcealed() != concealed)
            {
                pin->setConcealed(concealed);
                ++changed;
                if (concealed && pin->isSelected())
                {
                    pin->setSelected(false);
                    selectionCleared = true;
                }
            }
        }
        if (selectionCleared)
        {
            // 切组、移组或合并分组都可能把已选中的图收起来：隐藏即退选，后续整组动作才不会误伤不可见图。
            publishSelection();
        }
        return changed;
    }

    void PinManager::closeAll()
    {
        // 逐个关掉：每个窗口关的时候会回调 forget，这里不能边遍历边 erase，先整份挪出来再收尾
        auto pending = std::move(m_pins);
        m_pins.clear();
        // 一张都不剩，Solo 主角也随 pending 一起没了：清掉指针，不留一个指向已删窗口的悬空引用
        m_solo = nullptr;
        for (auto &pin: pending)
        {
            // 整桌关掉走的也是「关闭」那一档：这些像素还按得回来，与销毁不是一回事
            recordClosedPin(*pin);
            pin->close();
        }
        // 整桌都收走了，「收起全部」这一档也随之为空桌上的假状态，下一次贴新图不该被它挡住
        m_allConcealed = false;
        // 一张都不剩时活动组回到第一组：下次贴一张回来落在有名字的一组上，而不是一个幽灵组号
        normalizeActiveGroup();
        emit pinCountChanged(0);
    }

    void PinManager::refreshThemeIcons()
    {
        for (auto &pin: m_pins)
        {
            pin->refreshThemeIcons();
        }
    }

    void PinManager::recordClosedPin(const PinWindow &pin)
    {
        m_closedPins.push_front(ClosedPin{pin.image(), pin.state().sourceFile});
        // 超出上限就挤掉最旧的一条：这份册子的用途是「手滑关错了按回来」，不是历史册
        while (m_closedPins.size() > kClosedPinHistorySize)
        {
            m_closedPins.pop_back();
        }
    }

    std::optional<ClosedPin> PinManager::takeClosedPin()
    {
        if (m_closedPins.empty())
        {
            return {};
        }
        // 后进的先出：手滑关掉的那张总是刚摆上去的那一张，与最近选区那几档同一取向
        auto taken = m_closedPins.front();
        m_closedPins.pop_front();
        return taken;
    }

    int PinManager::closedPinCount() const noexcept
    {
        return static_cast<int>(m_closedPins.size());
    }

    void PinManager::forget(PinWindow *window, const PinClosure closure)
    {
        const auto found = std::ranges::find_if(m_pins, [window](const auto &held) { return held.get() == window; });
        if (found == m_pins.end())
        {
            return;
        }

        // 抄像素要趁窗口还在：销毁那一档就是不抄，托盘的「重新贴出」从此再也碰不到它
        if (closure == PinClosure::Closed)
        {
            recordClosedPin(**found);
        }
        // 先摘出所有权再让容器删条目：erase 会直接析构 unique_ptr 里的窗口，
        // 而这回调可能就在该窗口自己的事件处理栈上，必须留到事件循环再删
        auto owned = std::move(*found);
        m_pins.erase(found);
        owned.release()->deleteLater();
        // 关掉的若正是 Solo 的主角，这一档先落掉：下面的显隐重算才看得见其余几张
        if (m_solo == window)
        {
            m_solo = nullptr;
        }
        // 关掉的若是活动组的最后一张，剩下的组要顶上来：不然桌上一张不剩，看不出是关掉了还是出错了
        normalizeActiveGroup();
        applyGroupVisibility();
        // 少了一张，选中集的张数读数跟着改（关掉的若在选中集里，它已经不在册了）
        publishSolo();
        publishSelection();
        emit pinCountChanged(count());
    }

} // namespace GyanisScribe::Gui
