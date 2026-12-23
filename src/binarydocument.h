#pragma once

#include "calibration.h"

#include <QByteArray>
#include <QString>

namespace openj7 {

class BinaryDocument {
public:
    bool load(const QString &path, QString *error);
    bool save(QString *error);
    bool saveAs(const QString &path, QString *error);

    bool isOpen() const { return !path_.isEmpty(); }
    bool isDirty() const { return dirty_; }
    const QString &path() const { return path_; }
    const QByteArray &bytes() const { return bytes_; }
    QString sha256() const;

    bool readCell(quint64 offset, int width, StorageKind storage,
                  qint64 *value, quint16 *raw, QString *error) const;
    bool writeCell(quint64 offset, int width, StorageKind storage,
                   qint64 value, QString *error);

private:
    QByteArray bytes_;
    QString path_;
    bool dirty_ = false;
};

}
