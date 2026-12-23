#pragma once

#include "calibration.h"

#include <QString>

namespace openj7 {

class CalibrationMapReader {
public:
    static MapReadResult readJ7(const QString &path);
    static MapReadResult readA2l(const QString &path);
};

}
