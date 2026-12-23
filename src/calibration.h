#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace openj7 {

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
