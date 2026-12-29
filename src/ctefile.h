#pragma once

#include "calibration.h"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace openj7 {

struct CteFlag {
    QString label;
    bool enabled = false;
};

struct CteCalibration {
    quint32 identifier = 0;
    QString name;
    CalibrationRecordKind recordKind = CalibrationRecordKind::Numeric;
    int rows = 1;
    int columns = 1;
    QVector<double> values;
    QVector<CteFlag> flags;
};

struct CteReadResult {
    QVector<CteCalibration> calibrations;
    QString error;

    bool ok() const { return error.isEmpty() && !calibrations.isEmpty(); }
};

class CteFile {
public:
    static CteReadResult read(const QString &path);
    static CteReadResult parse(const QByteArray &data);
    static QByteArray serialize(const CteCalibration &calibration, QString *error);
    static QString identifierText(quint32 identifier);
};

}
