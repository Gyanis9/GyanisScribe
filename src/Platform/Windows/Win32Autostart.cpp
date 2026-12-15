#include "Platform/Windows/Win32Autostart.h"

#include <QDir>

namespace GyanisScribe::Platform
{
    QString autostartCommandLine(const QString &executablePath)
    {
        const auto trimmed = executablePath.trimmed();
        if (trimmed.isEmpty())
        {
            return {};
        }
        return QLatin1Char('"') + QDir::toNativeSeparators(trimmed) + QLatin1Char('"');
    }

    bool isAutostartDisabledByShell(const QByteArray &state)
    {
        return !state.isEmpty() && (static_cast<quint8>(state.at(0)) & 0x01u) != 0;
    }
} // namespace GyanisScribe::Platform
