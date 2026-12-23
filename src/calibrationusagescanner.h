#pragma once

#include <QByteArray>
#include <QSet>

namespace openj7 {

struct CalibrationUsageScanResult {
    bool isOpenJ7Image = false;
    QSet<quint16> referencedAddresses;
};

class CalibrationUsageScanner final {
public:
    static CalibrationUsageScanResult scan(const QByteArray &image);
};

}
