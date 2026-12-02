#pragma once

#include <QString>
#include <QJsonArray>
#include <QJsonObject>

struct DirInfo {
    QString name;
    QString path;
    quint64 sizeBytes = 0;
    quint64 fileCount = 0;
    quint64 dirCount = 0;
};

struct DriveInfo {
    QString drive;
    quint64 totalBytes = 0;
    quint64 usedBytes = 0;
    quint64 freeBytes = 0;
};

struct ScanProgress {
    int processed = 0;
    int total = 0;
    QString phase;
    QString currentPath;
};

inline DirInfo dirInfoFromJson(const QJsonObject &object)
{
    return {
        object.value("name").toString(),
        object.value("path").toString(),
        quint64(object.value("size_bytes").toDouble()),
        quint64(object.value("file_count").toDouble()),
        quint64(object.value("dir_count").toDouble()),
    };
}

inline QList<DirInfo> dirInfoListFromJson(const QJsonArray &array)
{
    QList<DirInfo> result;
    result.reserve(array.size());
    for (const auto &value : array) {
        result.append(dirInfoFromJson(value.toObject()));
    }
    return result;
}

inline ScanProgress scanProgressFromJson(const QJsonObject &object)
{
    return {
        object.value("processed").toInt(),
        object.value("total").toInt(),
        object.value("phase").toString(),
        object.value("current_path").toString(),
    };
}
