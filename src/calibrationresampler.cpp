#include "calibrationresampler.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <QSet>

namespace openj7 {
namespace {

struct AxisValue {
    double value = 0.0;
    bool physical = false;
    bool rawDomain = false;
    QString unit;
    QString label;
    QString reference;
    StorageKind rawStorage = StorageKind::Unknown;
    int index = -1;
    int count = 0;
};

struct Interval {
    int first = -1;
    double fraction = 0.0;
    bool extrapolated = false;
};

bool unitsMatch(const AxisValue &input, const QString &axisUnit,
                const QString &axisLabel)
{
    const QString inputUnit = input.unit.simplified().toCaseFolded();
    const QString targetUnit = axisUnit.simplified().toCaseFolded();
    if (!inputUnit.isEmpty() && !targetUnit.isEmpty())
        return inputUnit == targetUnit;
    const QString inputLabel = input.label.simplified().toCaseFolded();
    const QString targetLabel = axisLabel.simplified().toCaseFolded();
    return !inputLabel.isEmpty() && inputLabel == targetLabel;
}

bool labelsMatch(const QString &left, const QString &right)
{
    return !left.simplified().isEmpty()
        && left.simplified().compare(right.simplified(), Qt::CaseInsensitive) == 0;
}

bool findInterval(const QVector<double> &axis, double value, Interval *interval)
{
    if (!interval || axis.size() < 2 || !std::isfinite(value)
        || !std::isfinite(axis.first()) || !std::isfinite(axis.at(1)))
        return false;
    const bool increasing = axis.at(1) > axis.first();
    if (axis.at(1) == axis.first())
        return false;
    for (int index = 0; index + 1 < axis.size(); ++index) {
        const double left = axis.at(index);
        const double right = axis.at(index + 1);
        if (!std::isfinite(left) || !std::isfinite(right)
            || (increasing ? right <= left : right >= left))
            return false;
    }

    int first = 0;
    if (increasing) {
        if (value <= axis.first()) {
            first = 0;
        } else if (value >= axis.last()) {
            first = axis.size() - 2;
        } else {
            for (int index = 0; index + 1 < axis.size(); ++index) {
                if (value <= axis.at(index + 1)) {
                    first = index;
                    break;
                }
            }
        }
    } else {
        if (value >= axis.first()) {
            first = 0;
        } else if (value <= axis.last()) {
            first = axis.size() - 2;
        } else {
            for (int index = 0; index + 1 < axis.size(); ++index) {
                if (value >= axis.at(index + 1)) {
                    first = index;
                    break;
                }
            }
        }
    }

    const double span = axis.at(first + 1) - axis.at(first);
    if (span == 0.0)
        return false;
    const double fraction = (value - axis.at(first)) / span;
    interval->first = first;
    interval->fraction = fraction;
    interval->extrapolated = fraction < 0.0 || fraction > 1.0;
    return true;
}

bool storageRange(const Calibration &calibration, qint64 *minimum, qint64 *maximum)
{
    if (!minimum || !maximum)
        return false;
    const bool signedValue = calibration.storage == StorageKind::Int8
        || calibration.storage == StorageKind::Int16LittleEndian
        || calibration.storage == StorageKind::Int16BigEndian;
    if (calibration.storage == StorageKind::Unknown
        || calibration.storage == StorageKind::UInt16Separated
        || (calibration.elementWidth != 1 && calibration.elementWidth != 2))
        return false;
    if (signedValue) {
        *minimum = calibration.elementWidth == 1 ? -128 : -32768;
        *maximum = calibration.elementWidth == 1 ? 127 : 32767;
    } else {
        *minimum = 0;
        *maximum = calibration.elementWidth == 1 ? 255 : 65535;
    }
    return true;
}

bool hasUsableConversion(const Calibration &calibration)
{
    return calibration.hasUsableValueConversion();
}

bool readCalibrationValues(const Calibration &calibration,
                           const BinaryDocument &document,
                           bool rawDomain, QVector<double> *values, QString *error)
{
    if (!values || calibration.recordKind != CalibrationRecordKind::Numeric
        || !calibration.valuesEditable
        || (!rawDomain && !hasUsableConversion(calibration))) {
        if (error)
            *error = rawDomain
                ? QStringLiteral("Карту нельзя прочитать в raw-домене.")
                : QStringLiteral("Карта не имеет поддерживаемого преобразования значений.");
        return false;
    }
    qint64 minimum = 0;
    qint64 maximum = 0;
    if (!storageRange(calibration, &minimum, &maximum)) {
        if (error)
            *error = QStringLiteral("Формат хранения карты не поддерживается пересчётом.");
        return false;
    }

    const int count = calibration.rows * calibration.columns;
    const quint64 stride = calibration.storage == StorageKind::UInt16Separated
        ? 1u : static_cast<quint64>(calibration.elementWidth);
    values->clear();
    values->reserve(count);
    const quint32 imageAddress = binaryImageAddress(calibration.targetAddress);
    for (int index = 0; index < count; ++index) {
        if (imageAddress > std::numeric_limits<quint64>::max()
                - calibration.binarySegmentOffset
            || (calibration.storage == StorageKind::UInt16Separated
                && calibration.binarySegmentOffset + imageAddress
                    > std::numeric_limits<quint64>::max() - 0x100u)) {
            if (error)
                *error = QStringLiteral("Адрес ячейки карты переполнен.");
            return false;
        }
        const quint64 offset = calibration.binarySegmentOffset + imageAddress
            + static_cast<quint64>(index) * stride;
        qint64 raw = 0;
        QString readError;
        if (!document.readCell(offset, calibration.elementWidth, calibration.storage,
                               &raw, nullptr, &readError)) {
            if (error)
                *error = readError;
            return false;
        }
        double value = static_cast<double>(raw);
        if (!rawDomain && !calibration.rawToPhysical(value, &value)) {
            if (error)
                *error = QStringLiteral("Карта содержит значение, которое нельзя преобразовать.");
            return false;
        }
        values->append(value);
    }
    return true;
}

QVector<double> effectiveAxis(const Calibration &calibration, bool xAxis,
                              const QVector<double> &overrideValues,
                              bool *physicalCoordinates)
{
    const int count = xAxis ? calibration.columns : calibration.rows;
    const QVector<double> &declared = xAxis
        ? calibration.xAxisValues : calibration.yAxisValues;
    if (overrideValues.size() == count) {
        if (physicalCoordinates)
            *physicalCoordinates = false;
        return overrideValues;
    }
    if (declared.size() == count) {
        if (physicalCoordinates)
            *physicalCoordinates = true;
        return declared;
    }

    const QString reference = xAxis
        ? calibration.xAxisReference : calibration.yAxisReference;
    const QString label = xAxis ? calibration.xAxisLabel : calibration.yAxisLabel;
    if (reference.isEmpty() && label.simplified().isEmpty())
        return {};
    QVector<double> indices;
    indices.reserve(count);
    for (int index = 0; index < count; ++index)
        indices.append(count <= 1 ? 0.0
                                  : static_cast<double>(index) / (count - 1));
    if (physicalCoordinates)
        *physicalCoordinates = false;
    return indices;
}

bool resolveAxisInput(const AxisValue &input, const Calibration &calibration,
                      bool xAxis, const QVector<double> &overrideValues,
                      bool rawDomain, double *value,
                      QVector<double> *coordinates, QString *error)
{
    const int count = xAxis ? calibration.columns : calibration.rows;
    const QString unit = xAxis ? calibration.xAxisUnit : calibration.yAxisUnit;
    const QString label = xAxis ? calibration.xAxisLabel : calibration.yAxisLabel;
    const QString reference = xAxis
        ? calibration.xAxisReference : calibration.yAxisReference;
    bool physicalCoordinates = false;
    *coordinates = effectiveAxis(calibration, xAxis, overrideValues,
                                  &physicalCoordinates);
    if (coordinates->size() != count) {
        if (error)
            *error = QStringLiteral("У карты «%1» нет данных оси %2.")
                .arg(calibration.name, xAxis ? QStringLiteral("X") : QStringLiteral("Y"));
        return false;
    }

    if (physicalCoordinates && input.physical && unitsMatch(input, unit, label)) {
        *value = input.value;
        return true;
    }

    const bool manualCoordinates = overrideValues.size() == count;
    if (manualCoordinates && input.physical && unitsMatch(input, unit, label)) {
        *value = input.value;
        return true;
    }
    if (rawDomain && manualCoordinates && input.rawDomain
        && input.rawStorage == calibration.storage && labelsMatch(input.label, label)) {
        *value = input.value;
        return true;
    }

    const bool sameReference = !input.reference.isEmpty() && input.reference == reference;
    const bool sameLabel = labelsMatch(input.label, label);
    const bool normalizedBinding = input.index >= 0 && input.count > 0
        && input.index < input.count
        && (sameReference || (rawDomain && !input.rawDomain && sameLabel));
    if (normalizedBinding) {
        const double fraction = input.count <= 1 ? 0.0
            : static_cast<double>(input.index) / (input.count - 1);
        if (input.count == count && (sameReference || physicalCoordinates))
            *value = coordinates->at(input.index);
        else
            *value = coordinates->first()
                + (coordinates->last() - coordinates->first()) * fraction;
        return true;
    }

    if (error) {
        *error = QStringLiteral("Вход «%1» (%2 %3) нельзя сопоставить с осью %4 карты "
                                "«%5»: физические координаты этой оси отсутствуют в .j7. "
                                "Нужны реальные узлы оси, а не значения от другой карты.")
            .arg(input.label)
            .arg(input.value, 0, 'g', 8)
            .arg(input.unit)
            .arg(xAxis ? QStringLiteral("X") : QStringLiteral("Y"), calibration.name);
    }
    return false;
}

bool evaluate(const Calibration &calibration, const QVector<double> &data,
              double x, double y, const QVector<double> &xCoordinates,
              const QVector<double> &yCoordinates, double *result,
              bool *extrapolated)
{
    Interval xInterval;
    if (!findInterval(xCoordinates, x, &xInterval))
        return false;
    if (calibration.rows == 1) {
        const double left = data.at(xInterval.first);
        const double right = data.at(xInterval.first + 1);
        *result = left + (right - left) * xInterval.fraction;
        *extrapolated = xInterval.extrapolated;
        return std::isfinite(*result);
    }

    Interval yInterval;
    if (!findInterval(yCoordinates, y, &yInterval))
        return false;
    const int width = calibration.columns;
    const double lowerLeft = data.at(yInterval.first * width + xInterval.first);
    const double lowerRight = data.at(yInterval.first * width + xInterval.first + 1);
    const double upperLeft = data.at((yInterval.first + 1) * width + xInterval.first);
    const double upperRight = data.at((yInterval.first + 1) * width + xInterval.first + 1);
    const double lower = lowerLeft + (lowerRight - lowerLeft) * xInterval.fraction;
    const double upper = upperLeft + (upperRight - upperLeft) * xInterval.fraction;
    *result = lower + (upper - lower) * yInterval.fraction;
    *extrapolated = xInterval.extrapolated || yInterval.extrapolated;
    return std::isfinite(*result);
}

bool targetCellOffset(const Calibration &calibration, quint64 addressBase,
                      int index, quint64 *offset)
{
    const quint32 imageAddress = binaryImageAddress(calibration.targetAddress);
    if (!offset || imageAddress < addressBase || index < 0)
        return false;
    const quint64 relative = static_cast<quint64>(imageAddress) - addressBase;
    const quint64 stride = calibration.storage == StorageKind::UInt16Separated
        ? 1u : static_cast<quint64>(calibration.elementWidth);
    if (relative > std::numeric_limits<quint64>::max() - calibration.binarySegmentOffset
        || static_cast<quint64>(index) > (std::numeric_limits<quint64>::max()
                                         - calibration.binarySegmentOffset - relative) / stride)
        return false;
    *offset = calibration.binarySegmentOffset + relative
        + static_cast<quint64>(index) * stride;
    return true;
}

bool targetStorageRange(const Calibration &calibration, qint64 *minimum, qint64 *maximum)
{
    const bool signedValue = calibration.storage == StorageKind::Int8
        || calibration.storage == StorageKind::Int16LittleEndian
        || calibration.storage == StorageKind::Int16BigEndian;
    if (!minimum || !maximum || calibration.storage == StorageKind::Unknown
        || calibration.storage == StorageKind::UInt16Separated
        || (calibration.elementWidth != 1 && calibration.elementWidth != 2))
        return false;
    *minimum = signedValue ? (calibration.elementWidth == 1 ? -128 : -32768) : 0;
    *maximum = signedValue ? (calibration.elementWidth == 1 ? 127 : 32767)
                           : (calibration.elementWidth == 1 ? 255 : 65535);
    return true;
}

} // namespace

CalibrationResampleResult CalibrationResampler::calculate(
    const Calibration &target, quint64 targetAddressBase,
    const QVector<int> &targetCellIndices,
    const QVector<Calibration> &sourceCalibrations,
    const BinaryDocument &sourceDocument,
    const QVector<CalibrationResampleStep> &steps)
{
    CalibrationResampleResult result;
    result.rawDomain = !target.valueConversionKnown;
    if (steps.isEmpty()) {
        result.error = QStringLiteral("Добавьте хотя бы одну карту в цепочку пересчёта.");
        return result;
    }
    if (target.recordKind != CalibrationRecordKind::Numeric || target.rows <= 0
        || target.columns <= 1 || !target.valuesEditable
        || (!result.rawDomain && !hasUsableConversion(target))) {
        result.error = result.rawDomain
            ? QStringLiteral("Целевая калибровка не поддерживает raw-пересчёт.")
            : QStringLiteral("Целевая калибровка должна быть редактируемой картой "
                             "с поддерживаемым преобразованием значений.");
        return result;
    }
    qint64 targetMinimum = 0;
    qint64 targetMaximum = 0;
    if (!targetStorageRange(target, &targetMinimum, &targetMaximum)) {
        result.error = QStringLiteral("Формат хранения целевой карты не поддерживается.");
        return result;
    }

    QVector<int> indices = targetCellIndices;
    if (indices.isEmpty()) {
        indices.reserve(target.rows * target.columns);
        for (int index = 0; index < target.rows * target.columns; ++index)
            indices.append(index);
    }
    QSet<int> seen;
    for (const int index : indices) {
        if (index < 0 || index >= target.rows * target.columns || seen.contains(index)) {
            result.error = QStringLiteral("Выделение содержит повторную или недоступную ячейку.");
            return result;
        }
        seen.insert(index);
    }

    QVector<QVector<double>> sourceData;
    sourceData.reserve(steps.size());
    for (const CalibrationResampleStep &step : steps) {
        if (step.sourceCalibrationIndex < 0
            || step.sourceCalibrationIndex >= sourceCalibrations.size()) {
            result.error = QStringLiteral("В цепочке выбрана недоступная исходная карта.");
            return result;
        }
        const Calibration &source = sourceCalibrations.at(step.sourceCalibrationIndex);
        if (source.rows <= 1 && source.columns <= 1) {
            result.error = QStringLiteral("Калибровка «%1» является скаляром, а не картой.")
                .arg(source.name);
            return result;
        }
        if (source.columns <= 1) {
            result.error = QStringLiteral("Калибровка «%1» должна быть кривой по X "
                                          "или картой с двумя осями.").arg(source.name);
            return result;
        }
        if ((!source.valueConversionKnown) != result.rawDomain) {
            result.error = QStringLiteral("Карта «%1» использует другой режим значений. "
                                          "Нельзя смешивать raw- и физические данные в цепочке.")
                .arg(source.name);
            return result;
        }
        QVector<double> values;
        if (!readCalibrationValues(source, sourceDocument, result.rawDomain,
                                   &values, &result.error))
            return result;
        sourceData.append(std::move(values));
        bool ignoredPhysical = false;
        const QVector<double> xCoordinates = effectiveAxis(
            source, true, step.xAxisCoordinates, &ignoredPhysical);
        const QVector<double> yCoordinates = source.rows > 1
            ? effectiveAxis(source, false, step.yAxisCoordinates, &ignoredPhysical)
            : QVector<double>{};
        if (xCoordinates.size() != source.columns
            || (source.rows > 1 && yCoordinates.size() != source.rows)) {
            result.error = QStringLiteral("У карты «%1» не определены координаты осей.")
                .arg(source.name);
            return result;
        }
    }

    QVector<AxisValue> targetX;
    QVector<AxisValue> targetY;
    targetX.reserve(target.columns);
    targetY.reserve(target.rows);
    for (int column = 0; column < target.columns; ++column) {
        AxisValue axis;
        axis.label = target.xAxisLabel;
        axis.unit = target.xAxisUnit;
        axis.reference = target.xAxisReference;
        axis.index = column;
        axis.count = target.columns;
        axis.physical = target.xAxisValues.size() == target.columns;
        if (axis.physical)
            axis.value = target.xAxisValues.at(column);
        else if (axis.reference.isEmpty() && axis.label.simplified().isEmpty()) {
            result.error = QStringLiteral("Для целевой карты не определена ось X.");
            return result;
        }
        targetX.append(axis);
    }
    for (int row = 0; row < target.rows; ++row) {
        AxisValue axis;
        axis.label = target.yAxisLabel;
        axis.unit = target.yAxisUnit;
        axis.reference = target.yAxisReference;
        axis.index = row;
        axis.count = target.rows;
        axis.physical = target.yAxisValues.size() == target.rows;
        if (axis.physical)
            axis.value = target.yAxisValues.at(row);
        else if (target.rows > 1 && axis.reference.isEmpty()
                 && axis.label.simplified().isEmpty()) {
            result.error = QStringLiteral("Для целевой карты не определена ось Y.");
            return result;
        }
        targetY.append(axis);
    }

    const QString sourceUnit = sourceCalibrations.at(steps.last().sourceCalibrationIndex)
                                   .valueUnit.trimmed().toCaseFolded();
    const QString targetUnit = target.valueUnit.trimmed().toCaseFolded();
    if (!result.rawDomain && !sourceUnit.isEmpty() && !targetUnit.isEmpty()
        && sourceUnit != targetUnit) {
        result.error = QStringLiteral("Единицы результата последней карты (%1) "
                                      "не совпадают с целевой калибровкой (%2).")
            .arg(sourceUnit, targetUnit);
        return result;
    }
    if (result.rawDomain) {
        const Calibration &lastSource = sourceCalibrations.at(
            steps.last().sourceCalibrationIndex);
        if (!labelsMatch(lastSource.valueAxisLabel, target.valueAxisLabel)
            || lastSource.storage != target.storage) {
            result.error = QStringLiteral("В режиме только .j7 конечная величина и тип "
                "хранения должны совпадать с целевой картой. Текущий результат: «%1», "
                "цель: «%2».").arg(lastSource.valueAxisLabel, target.valueAxisLabel);
            return result;
        }
    }

    result.cells.reserve(indices.size());
    for (const int cellIndex : indices) {
        const int row = cellIndex / target.columns;
        const int column = cellIndex % target.columns;
        QVector<AxisValue> outputs;
        outputs.reserve(steps.size());
        double finalPhysical = 0.0;
        bool cellExtrapolated = false;

        for (int stepIndex = 0; stepIndex < steps.size(); ++stepIndex) {
            const CalibrationResampleStep &step = steps.at(stepIndex);
            const Calibration &source = sourceCalibrations.at(step.sourceCalibrationIndex);
            auto inputFor = [&](int binding, AxisValue *input) {
                if (!input)
                    return false;
                if (binding == 0) {
                    *input = targetX.at(column);
                    return true;
                }
                if (binding == 1 && target.rows > 1) {
                    *input = targetY.at(row);
                    return true;
                }
                const int outputIndex = binding - 2;
                if (outputIndex >= 0 && outputIndex < outputs.size()) {
                    *input = outputs.at(outputIndex);
                    return true;
                }
                return false;
            };

            AxisValue xInput;
            double xCoordinate = 0.0;
            QVector<double> xCoordinates;
            if (!inputFor(step.xInput, &xInput)
                || !resolveAxisInput(xInput, source, true, step.xAxisCoordinates,
                                     result.rawDomain, &xCoordinate,
                                     &xCoordinates, &result.error))
                return result;

            double yCoordinate = 0.0;
            QVector<double> yCoordinates;
            if (source.rows > 1) {
                AxisValue yInput;
                if (!inputFor(step.yInput, &yInput)
                    || !resolveAxisInput(yInput, source, false, step.yAxisCoordinates,
                                         result.rawDomain, &yCoordinate,
                                         &yCoordinates, &result.error))
                    return result;
            }

            double value = 0.0;
            bool stageExtrapolated = false;
            if (!evaluate(source, sourceData.at(stepIndex), xCoordinate, yCoordinate,
                          xCoordinates, yCoordinates, &value, &stageExtrapolated)) {
                result.error = QStringLiteral("Не удалось интерполировать карту «%1». "
                                              "Проверьте координаты её осей.")
                    .arg(source.name);
                return result;
            }
            cellExtrapolated = cellExtrapolated || stageExtrapolated;
            finalPhysical = value;
            AxisValue output;
            output.value = value;
            output.physical = !result.rawDomain;
            output.rawDomain = result.rawDomain;
            output.rawStorage = source.storage;
            output.unit = source.valueUnit;
            output.label = source.valueAxisLabel.isEmpty()
                ? source.name : source.valueAxisLabel;
            outputs.append(output);
        }

        double raw = finalPhysical;
        if (!result.rawDomain && !target.physicalToRaw(finalPhysical, &raw)) {
            result.error = QStringLiteral("Результат для ячейки %1 нельзя перевести "
                                          "в формат целевой калибровки.").arg(cellIndex + 1);
            return result;
        }
        if (!std::isfinite(raw)
            || raw < static_cast<double>(targetMinimum) - 0.5
            || raw > static_cast<double>(targetMaximum) + 0.5) {
            result.error = QStringLiteral("Результат для ячейки %1 выходит за диапазон "
                                          "хранения целевой карты.").arg(cellIndex + 1);
            return result;
        }
        const qint64 rounded = static_cast<qint64>(std::llround(raw));
        if (rounded < targetMinimum || rounded > targetMaximum) {
            result.error = QStringLiteral("Округлённый результат для ячейки %1 "
                                          "выходит за диапазон хранения.").arg(cellIndex + 1);
            return result;
        }
        result.cells.append({cellIndex, rounded, finalPhysical, cellExtrapolated});
    }
    return result;
}

} // namespace openj7
