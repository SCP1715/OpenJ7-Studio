#pragma once

#include "calibration.h"

#include <QByteArray>
#include <QString>

namespace openj7 {

class CalibrationMapReader {
public:
    static MapReadResult readJ7(const QString &path);
    static MapReadResult readA2l(const QString &path);
    static void resolveRuntimeAxes(QVector<Calibration> &calibrations,
                                   const QByteArray &binary);
};

}
