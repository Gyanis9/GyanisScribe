#include "App/HotkeyFailureReport.h"

#include "App/CustomHotkeys.h"
#include "App/HotkeyLabels.h"
#include "Base/Text.h"

#include <algorithm>

namespace
{
    using GyanisScribe::Base::Error;
    using GyanisScribe::Base::ErrorCode;

    QString shortReason(const Error &error)
    {
        if (error.code == ErrorCode::Busy)
        {
            return GyanisScribe::Base::uiText("已被其他程序占用");
        }
        return GyanisScribe::Base::uiText("登记失败");
    }
} // namespace

namespace GyanisScribe::App
{
    Gui::ToastCard buildHotkeyFailureCard(const Core::HotkeyReloadReport &report)
    {
        Gui::ToastCard card;

        const int fixedCount  = static_cast<int>(report.failures.size());
        const int customCount = static_cast<int>(report.customFailures.size());
        const int total       = fixedCount + customCount;
        if (fixedCount > 0 && customCount > 0)
        {
            card.title = QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("{} 个快捷键未能注册"), total).c_str());
        }
        else if (fixedCount > 0)
        {
            card.title = QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("{} 个全局快捷键未能注册"), fixedCount).c_str());
        }
        else if (customCount > 0)
        {
            card.title = QString::fromUtf8(Base::uiFormat(Base::uiTextUtf8("{} 个自定义快捷键未能注册"), customCount).c_str());
        }

        QStringList reasons;
        for (const auto &failure: report.failures)
        {
            card.lines << QStringLiteral("%1  %2").arg(hotkeyActionLabel(failure.action), failure.combination);
            reasons << shortReason(failure.error);
        }
        for (const auto &failure: report.customFailures)
        {
            QString label = failure.token;
            if (const auto action = trayActionForToken(failure.token); action.has_value())
            {
                const auto known = bindableActionLabel(*action);
                if (!known.isEmpty())
                {
                    label = known;
                }
            }
            card.lines << QStringLiteral("%1  %2").arg(label, failure.combination);
            reasons << shortReason(failure.error);
        }

        const auto busyReason = Base::uiText("已被其他程序占用");
        const auto isBusy     = [&busyReason](const QString &reason) { return reason == busyReason; };
        const bool allBusy    = !reasons.isEmpty() && std::all_of(reasons.begin(), reasons.end(), isBusy);
        const bool anyBusy    = std::any_of(reasons.begin(), reasons.end(), isBusy);
        if (allBusy)
        {
            card.footer = Base::uiText("这些组合键已被其他程序占用。可在「设置 → 快捷键」更换组合，详细原因见日志。");
        }
        else if (anyBusy)
        {
            card.footer = Base::uiText("部分组合键已被其他程序占用，其余未能注册。可在「设置 → 快捷键」更换组合，详细原因见日志。");
        }
        else if (!reasons.isEmpty())
        {
            card.footer = Base::uiText("这些快捷键未能注册。可在「设置 → 快捷键」更换组合，详细原因见日志。");
        }
        return card;
    }
} // namespace GyanisScribe::App
