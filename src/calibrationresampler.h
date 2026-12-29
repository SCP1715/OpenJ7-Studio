#pragma once

#include "binarydocument.h"
#include "calibration.h"

#include <QVector>

namespace openj7 {

struct CalibrationResampleStep {
    int sourceCalibrationIndex = -1;
    int xInput = -1;
    int yInput = -1;
    QString outputName;
    QVector<double> xAxisCoordinates;
    QVector<double> yAxisCoordinates;
};

struct ResampledCell {
    int index = -1;
    qint64 rawValue = 0;
    double outputValue = 0.0;
    bool extrapolated = false;
};

struct CalibrationResampleResult {
    QVector<ResampledCell> cells;
    QString error;
    bool rawDomain = false;

    bool ok() const { return error.isEmpty(); }
};

class CalibrationResampler {
public:
    static CalibrationResampleResult calculate(
        const Calibration &target, quint64 targetAddressBase,
        const QVector<int> &targetCellIndices,
        const QVector<Calibration> &sourceCalibrations,
        const BinaryDocument &sourceDocument,
        const QVector<CalibrationResampleStep> &steps);
};

}
