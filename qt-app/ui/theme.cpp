#include "theme.h"

#include <QFile>

namespace Theme {

QString stylesheet()
{
    QFile file(QStringLiteral(":/theme/diskpulse-dark.qss"));
    if (!file.open(QIODevice::ReadOnly)) {
        // 资源缺失不应让界面变白屏：返回空串等于回落到 Qt 默认外观，
        // 至少功能可用。真正的修复是检查 resources/theme.qrc 是否编进二进制。
        return QString();
    }
    return QString::fromUtf8(file.readAll());
}

}  // namespace Theme
