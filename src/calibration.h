#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <cmath>

namespace openj7 {

inline quint32 binaryImageAddress(quint32 mapAddress)
{
    // Старые CTM-карты адресуют кодовое окно C509 как FBC0xxxx,
    // а BIN содержит только само 64-КиБ окно без префикса.
    if ((mapAddress & 0xFFFF0000u) == 0xFBC00000u)
        return mapAddress & 0xFFFFu;
    return mapAddress;
}

enum class StorageKind {
    Unknown,
    UInt8,
    Int8,
    UInt16LittleEndian,
    Int16LittleEndian,
    UInt16BigEndian,
    Int16BigEndian,
    UInt16Separated
};

enum class CalibrationRecordKind {
    Numeric,
    Flags,
    Identification
};

struct IdentificationField {
    QString name;
    quint32 address = 0;
    int length = 0;
    bool relativeAddress = false;
};

struct Calibration {
    QString name;
    QString identifier;
    QStringList path;
    QString rootLabel;
    QStringList expectedBinSha256;
    quint64 binarySegmentOffset = 0;
    quint32 targetAddress = 0;
    int rows = 1;
    int columns = 1;
    QString xAxisLabel;
    QString yAxisLabel;
    QString valueAxisLabel;
    QString xAxisUnit;
    QString yAxisUnit;
    QString valueUnit;
    QString xAxisReference;
    QString yAxisReference;
    QVector<double> xAxisValues;
    QVector<double> yAxisValues;
    double valueScale = 1.0;
    double valueOffset = 0.0;
    bool valueConversionKnown = false;
    bool valueConversionReciprocal = false;
    double valueConversionNumerator = 0.0;
    double valueConversionDenominator = 1.0;
    quint32 cteIdentifier = 0;
    bool hasCteIdentifier = false;

    bool hasUsableValueConversion() const
    {
        if (!valueConversionKnown)
            return false;
        if (valueConversionReciprocal)
            return std::isfinite(valueConversionNumerator)
                && valueConversionNumerator != 0.0
                && std::isfinite(valueConversionDenominator)
                && valueConversionDenominator != 0.0;
        return std::isfinite(valueScale) && valueScale != 0.0
            && std::isfinite(valueOffset);
    }

    bool rawToPhysical(double raw, double *physical) const
    {
        if (!physical || !hasUsableValueConversion() || !std::isfinite(raw))
            return false;
        if (valueConversionReciprocal) {
            *physical = raw == 0.0 ? 0.0
                : valueConversionNumerator / (raw * valueConversionDenominator);
        } else {
            *physical = raw * valueScale + valueOffset;
        }
        return std::isfinite(*physical);
    }

    bool physicalToRaw(double physical, double *raw) const
    {
        if (!raw || !hasUsableValueConversion() || !std::isfinite(physical))
            return false;
        if (valueConversionReciprocal) {
            *raw = physical == 0.0 ? 0.0
                : valueConversionNumerator / (physical * valueConversionDenominator);
        } else {
            *raw = (physical - valueOffset) / valueScale;
        }
        return std::isfinite(*raw);
    }
    int elementWidth = 0;
    CalibrationRecordKind recordKind = CalibrationRecordKind::Numeric;
    int j7RecordIndex = -1;
    int j7ConstType = -1;
    StorageKind storage = StorageKind::Unknown;
    QVector<quint32> flagAddresses;
    QVector<QString> flagLabels;
    QString identificationDescription;
    QVector<IdentificationField> identificationFields;
    bool hasA2lType = false;
    bool valuesEditable = false;
};

struct MapReadResult {
    QVector<Calibration> calibrations;
    QStringList expectedBinSha256;
    QStringList warnings;
    QString error;

    bool ok() const { return error.isEmpty(); }
};

}
