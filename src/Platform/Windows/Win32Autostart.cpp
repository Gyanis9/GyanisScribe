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
} // namespace GyanisScribe::Platform
