#include "calibrationmapreader.h"

#include <QtEndian>
#include <QCryptographicHash>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QTextCodec>

#include <cmath>
#include <cstring>

namespace openj7 {
namespace {

constexpr quint32 kJ7AddressXor = 0x28A6FBB8u;
constexpr int kJ7HeaderSize = 22;

quint8 byteAt(const QByteArray &data, int offset)
{
    return static_cast<quint8>(data.at(offset));
}

quint16 readU16(const QByteArray &data, int offset)
{
    return static_cast<quint16>(byteAt(data, offset)
                                | (static_cast<quint16>(byteAt(data, offset + 1)) << 8));
}

quint32 readU32(const QByteArray &data, int offset)
{
    return static_cast<quint32>(byteAt(data, offset))
        | (static_cast<quint32>(byteAt(data, offset + 1)) << 8)
        | (static_cast<quint32>(byteAt(data, offset + 2)) << 16)
        | (static_cast<quint32>(byteAt(data, offset + 3)) << 24);
}

bool readF64(const QByteArray &data, int offset, double *value)
{
    if (!value || offset < 0 || offset > data.size() - static_cast<int>(sizeof(quint64)))
        return false;
    const auto *source = reinterpret_cast<const uchar *>(data.constData() + offset);
    const quint64 bits = qFromLittleEndian<quint64>(source);
    std::memcpy(value, &bits, sizeof(bits));
    return std::isfinite(*value);
}

QVector<double> uniformAxis(double start, double end, int count)
{
    if (count <= 0 || count > 255 || !std::isfinite(start) || !std::isfinite(end)
        || (count > 1 && start == end))
        return {};
    QVector<double> values;
    values.reserve(count);
    const double step = count <= 1 ? 0.0 : (end - start) / (count - 1);
    for (int index = 0; index < count; ++index)
        values.append(start + step * index);
    return values;
}

bool usableAxis(const QVector<double> &values, int count)
{
    if (count <= 0 || values.size() != count)
        return false;
    if (count == 1)
        return std::isfinite(values.first());

    const bool increasing = values.at(1) > values.at(0);
    if (values.at(1) == values.at(0))
        return false;
    for (int index = 1; index < count; ++index) {
        if (!std::isfinite(values.at(index))
            || (increasing && values.at(index) <= values.at(index - 1))
            || (!increasing && values.at(index) >= values.at(index - 1)))
            return false;
    }
    return std::isfinite(values.first());
}

int rpmScaleMaximum(const QByteArray &binary)
{
    constexpr int address = 0x613C;
    constexpr int count = 256;
    if (binary.size() < address + count)
        return 0;

    const QByteArray table = binary.mid(address, count);
    const QByteArray hash = QCryptographicHash::hash(
        table, QCryptographicHash::Sha256).toHex().toUpper();
    if (hash == QByteArrayLiteral("E318158BC64939A852A6CB64462C9C3667620D7CF9A97FA443F2255A9511E18B"))
        return 7650;
    if (hash == QByteArrayLiteral("E0033273CA6EA8EA06ED7A142CD5C7D4FEC885EBD97D7DF01BE26B72AFE677C8"))
        return 7470;
    if (hash == QByteArrayLiteral("6EB34C8CEA9BE46B5D7026060676D8F06CB1BE60D1867E2EF5946B7CF7D35274"))
        return 10200;
    return 0;
}

int axisCoordinateTarget(int index, int count)
{
    if (count <= 1)
        return 0;
    return qRound(index * 240.0 / (count - 1));
}

QVector<double> axisFromLookup(const QByteArray &lookup, int count,
                               double maximumInput, bool rpmAxis)
{
    if (lookup.isEmpty() || count <= 1 || maximumInput <= 0.0)
        return {};

    QVector<double> coordinates;
    coordinates.reserve(count);
    for (int point = 0; point < count; ++point) {
        const int target = rpmAxis && point == 0
            ? 1 : axisCoordinateTarget(point, count);
        int inputIndex = 0;
        while (inputIndex < lookup.size()
               && byteAt(lookup, inputIndex) < target)
            ++inputIndex;
        if (inputIndex >= lookup.size())
            return {};
        const double coordinate = point == count - 1
            ? maximumInput
            : maximumInput * inputIndex / (lookup.size() - 1);
        coordinates.append(coordinate);
    }
    return usableAxis(coordinates, count) ? coordinates : QVector<double>{};
}

QVector<double> runtimeAxis(const QString &reference, int count,
                            const QByteArray &binary)
{
    const QString handle = reference.trimmed().toUpper();
    static const QRegularExpression rpmHandle(
        QStringLiteral("^!(?:001|002)-613C-[0-9A-F]{2}$"));
    if (rpmHandle.match(handle).hasMatch()) {
        const int maximumRpm = rpmScaleMaximum(binary);
        if (maximumRpm == 0 || binary.size() < 0x613C + 256)
            return {};
        return axisFromLookup(binary.mid(0x613C, 256), count,
                              maximumRpm, true);
    }

    static const QRegularExpression throttleHandle(
        QStringLiteral("^!006-7208$"));
    if (throttleHandle.match(handle).hasMatch()) {
        if (binary.size() < 0x7208 + 101)
            return {};
        return axisFromLookup(binary.mid(0x7208, 101), count, 100.0, false);
    }

    static const QRegularExpression quantizedLoadHandle(
        QStringLiteral("^!(?:003|004)-(6064-6066|5EF2-5EF4)$"));
    const auto loadMatch = quantizedLoadHandle.match(handle);
    if (!loadMatch.hasMatch())
        return {};
    const int originAddress = loadMatch.captured(1) == QLatin1String("6064-6066")
        ? 0x6064 : 0x5EF2;
    const int stepAddress = originAddress + 2;
    if (stepAddress >= binary.size())
        return {};

    const quint16 origin = readU16(binary, originAddress);
    const quint8 scale = byteAt(binary, stepAddress);
    if (scale == 0 || count <= 1)
        return {};
    QVector<double> coordinates;
    coordinates.reserve(count);
    for (int point = 0; point < count; ++point) {
        const int target = axisCoordinateTarget(point, count);
        const quint64 steps = target == 0 ? 0u
            : (static_cast<quint64>(target) * 256u + scale - 1u) / scale;
        const quint64 coordinate = static_cast<quint64>(origin) + steps * 8u;
        if (coordinate > 0xFFFFu)
            return {};
        coordinates.append(static_cast<double>(coordinate));
    }
    return usableAxis(coordinates, count) ? coordinates : QVector<double>{};
}

bool applyConversion(double input, double scale, double offset, bool reciprocal,
                     double numerator, double denominator, double *output)
{
    if (!output || !std::isfinite(input))
        return false;
    if (reciprocal) {
        if (!std::isfinite(numerator) || !std::isfinite(denominator)
            || numerator == 0.0 || denominator == 0.0)
            return false;
        *output = input == 0.0 ? 0.0 : numerator / (input * denominator);
    } else {
        *output = input * scale + offset;
    }
    return std::isfinite(*output);
}

bool readFixedString(const QByteArray &data, int *offset, int width, QString *value,
                     QString *error, int limit = -1)
{
    const int available = limit < 0 ? data.size() : qMin(data.size(), limit);
    if (*offset < 0 || *offset + 1 + width > available) {
        if (error)
            *error = QStringLiteral("Усечённое строковое поле CTM.");
        return false;
    }
    const int length = byteAt(data, *offset);
    if (length > width) {
        if (error)
            *error = QStringLiteral("Некорректная длина строки CTM.");
        return false;
    }

    const QByteArray raw = data.mid(*offset + 1, length);
    QTextCodec *codec = QTextCodec::codecForName("Windows-1251");
    *value = codec ? codec->toUnicode(raw) : QString::fromLatin1(raw);
    *offset += 1 + width;
    return true;
}

StorageKind j7Storage(int type)
{
    // Значение 6 подтверждено как раздельные плоскости только для тарировки ДМРВ.
    switch (type) {
    case 0: return StorageKind::UInt8;
    case 1: return StorageKind::Int8;
    case 2: return StorageKind::UInt16LittleEndian;
    case 3: return StorageKind::Int16LittleEndian;
    case 4: return StorageKind::UInt16BigEndian;
    case 5: return StorageKind::Int16BigEndian;
    case 6: return StorageKind::UInt16Separated;
    default: return StorageKind::Unknown;
    }
}

int j7ElementWidth(int type)
{
    if (type == 0 || type == 1)
        return 1;
    if (type >= 2 && type <= 6)
        return 2;
    return 0;
}

bool parseNumber(const QString &text, quint32 *value)
{
    bool ok = false;
    const quint64 parsed = text.toULongLong(&ok, 0);
    if (!ok || parsed > 0xFFFFFFFFu)
        return false;
    *value = static_cast<quint32>(parsed);
    return true;
}

QString decodeA2l(const QByteArray &bytes)
{
    QTextCodec::ConverterState state;
    QTextCodec *utf8 = QTextCodec::codecForName("UTF-8");
    const QString decoded = utf8->toUnicode(bytes.constData(), bytes.size(), &state);
    if (state.invalidChars == 0)
        return decoded;
    QTextCodec *cp1251 = QTextCodec::codecForName("Windows-1251");
    return cp1251 ? cp1251->toUnicode(bytes) : QString::fromLocal8Bit(bytes);
}

StorageKind a2lStorage(const QString &type, int *width)
{
    if (type == QLatin1String("UBYTE")) {
        *width = 1;
        return StorageKind::UInt8;
    }
    if (type == QLatin1String("SBYTE")) {
        *width = 1;
        return StorageKind::Int8;
    }
    if (type == QLatin1String("UWORD")) {
        *width = 2;
        return StorageKind::UInt16LittleEndian;
    }
    if (type == QLatin1String("SWORD")) {
        *width = 2;
        return StorageKind::Int16LittleEndian;
    }
    *width = 0;
    return StorageKind::Unknown;
}

QString unescapeA2lString(QString value)
{
    value.replace(QStringLiteral("\\\""), QStringLiteral("\""));
    value.replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
    value.replace(QStringLiteral("\\n"), QStringLiteral("\n"));
    return value;
}

struct ValueConversion {
    QString unit;
    double scale = 1.0;
    double offset = 0.0;
    bool reciprocal = false;
    double numerator = 0.0;
    double denominator = 1.0;
    bool known = false;
};

QVector<double> readAxisCoordinates(const QString &axisBody,
                                    const QHash<QString, ValueConversion> &methods,
                                    QString *unit, QString *reference)
{
    const QRegularExpression referenceExpression(
        QStringLiteral("\\bFIX_AXIS\\s+NO_INPUT_QUANTITY\\s+(\\S+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto referenceMatch = referenceExpression.match(axisBody);
    const QString conversionName = referenceMatch.hasMatch()
        ? referenceMatch.captured(1) : QString();
    const QRegularExpression handleExpression(
        QStringLiteral("Opaque \\.j7 runtime-axis handle:\\s*(\\S+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto handleMatch = handleExpression.match(axisBody);
    if (handleMatch.hasMatch())
        *reference = handleMatch.captured(1);

    const QRegularExpression unitExpression(
        QStringLiteral("\\bPHYS_UNIT\\s+\"((?:\\\\.|[^\"])*)\""),
        QRegularExpression::CaseInsensitiveOption);
    const auto unitMatch = unitExpression.match(axisBody);
    if (unitMatch.hasMatch())
        *unit = unescapeA2lString(unitMatch.captured(1));

    const ValueConversion conversion = methods.value(conversionName);
    if (!conversion.known)
        return {};
    if (unit->isEmpty())
        *unit = conversion.unit;

    QVector<double> coordinates;
    const QRegularExpression distributedExpression(
        QStringLiteral("\\bFIX_AXIS_PAR_DIST\\s+([-+0-9.eE]+)\\s+([-+0-9.eE]+)\\s+(\\d+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const auto distributed = distributedExpression.match(axisBody);
    if (distributed.hasMatch()) {
        bool startOk = false;
        bool stepOk = false;
        const double start = distributed.captured(1).toDouble(&startOk);
        const double step = distributed.captured(2).toDouble(&stepOk);
        const int count = distributed.captured(3).toInt();
        if (!startOk || !stepOk || count <= 0 || count > 255
            || (count > 1 && qFuzzyIsNull(step)))
            return {};
        coordinates.reserve(count);
        for (int index = 0; index < count; ++index) {
            double coordinate = 0.0;
            if (!applyConversion(start + step * index, conversion.scale,
                                 conversion.offset, conversion.reciprocal,
                                 conversion.numerator, conversion.denominator,
                                 &coordinate))
                return {};
            coordinates.append(coordinate);
        }
        return coordinates;
    }

    const QRegularExpression listExpression(
        QStringLiteral("\\bFIX_AXIS_PAR_LIST\\s+([^\\r\\n]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto listMatch = listExpression.match(axisBody);
    if (!listMatch.hasMatch())
        return {};
    const QStringList tokens = listMatch.captured(1).split(
        QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (tokens.isEmpty() || tokens.size() > 255)
        return {};
    coordinates.reserve(tokens.size());
    for (const QString &token : tokens) {
        bool ok = false;
        const double value = token.toDouble(&ok);
        if (!ok)
            return {};
        double coordinate = 0.0;
        if (!applyConversion(value, conversion.scale, conversion.offset,
                             conversion.reciprocal, conversion.numerator,
                             conversion.denominator, &coordinate))
            return {};
        coordinates.append(coordinate);
    }
    return coordinates;
}

}

MapReadResult CalibrationMapReader::readJ7(const QString &path)
{
    MapReadResult result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = file.errorString();
        return result;
    }
    const QByteArray data = file.readAll();
    if (data.size() < kJ7HeaderSize || data.left(3) != QByteArray("CTM", 3)) {
        result.error = QStringLiteral("Файл не распознан как карта CTM/.j7.");
        return result;
    }

    const int major = byteAt(data, 3);
    const bool openOltProfile = major == 1;
    int offset = kJ7HeaderSize + (major == 7 ? 35 : 0);
    QVector<QPair<int, QString>> folders;
    int recordIndex = 0;

    while (offset < data.size()) {
        QString recordError;
        const int recordStart = offset;
        QString name;
        if (!readFixedString(data, &offset, 64, &name, &recordError)) {
            result.error = QStringLiteral("Запись %1: %2").arg(recordIndex).arg(recordError);
            return result;
        }
        if (offset + 4 > data.size()) {
            result.error = QStringLiteral("Усечённый заголовок записи CTM.");
            return result;
        }

        const int level = byteAt(data, offset);
        const int kind = byteAt(data, offset + 1);
        const int payloadLength = readU16(data, offset + 2);
        const int payloadOffset = offset + 4;
        const int payloadEnd = payloadOffset + payloadLength;
        if (payloadEnd < payloadOffset || payloadEnd > data.size()) {
            result.error = QStringLiteral("Размер записи CTM выходит за конец файла.");
            return result;
        }
        offset = payloadEnd;

        while (!folders.isEmpty() && folders.last().first >= level)
            folders.removeLast();
        if (kind == 0) {
            folders.append(qMakePair(level, name));
            ++recordIndex;
            continue;
        }
        if (kind == 4) {
            // Таблица адресов и блок подписей соответствуют CTM 3.1 и gen_j7.py.
            constexpr int addressTableOffset = 4;
            constexpr int addressCount = 8;
            constexpr int labelsOffset = 564;
            constexpr int labelWidth = 64;
            constexpr int labelRecordWidth = labelWidth + 1;
            if (payloadLength < labelsOffset + addressCount * 8 * labelRecordWidth) {
                result.error = QStringLiteral("У страницы флагов «%1» неполная таблица флагов.")
                                   .arg(name);
                return result;
            }

            Calibration calibration;
            calibration.name = name;
            calibration.identifier = QStringLiteral("J7_%1").arg(recordIndex);
            calibration.j7RecordIndex = recordIndex;
            calibration.cteIdentifier = readU32(data, payloadOffset);
            calibration.hasCteIdentifier = true;
            calibration.recordKind = CalibrationRecordKind::Flags;
            calibration.columns = 4;
            calibration.rows = 0;
            for (const auto &folder : folders)
                calibration.path.append(folder.second);

            for (int slot = 0; slot < addressCount; ++slot) {
                quint32 address = readU32(data, payloadOffset + addressTableOffset + slot * 4);
                if (!openOltProfile && slot == 0)
                    address ^= kJ7AddressXor;
                calibration.flagAddresses.append(address);
                if (address != 0 && address != 0xFFFFFFFFu)
                    calibration.rows += 8;
            }

            for (int index = 0; index < addressCount * 8; ++index) {
                int labelCursor = payloadOffset + labelsOffset + index * labelRecordWidth;
                QString label;
                if (!readFixedString(data, &labelCursor, labelWidth, &label,
                                     &recordError, payloadEnd)) {
                    result.error = QStringLiteral("Неверная подпись флага в «%1».").arg(name);
                    return result;
                }
                calibration.flagLabels.append(label);
            }
            calibration.valuesEditable = calibration.rows > 0;
            result.calibrations.append(calibration);
            ++recordIndex;
            continue;
        }
        if (kind == 5) {
            Calibration calibration;
            calibration.name = name;
            calibration.identifier = QStringLiteral("J7_%1").arg(recordIndex);
            calibration.j7RecordIndex = recordIndex;
            if (payloadLength >= 4) {
                calibration.cteIdentifier = readU32(data, payloadOffset);
                calibration.hasCteIdentifier = true;
            }
            calibration.recordKind = CalibrationRecordKind::Identification;
            calibration.valuesEditable = false;
            for (const auto &folder : folders)
                calibration.path.append(folder.second);

            // CTM хранит 8 адресов, 8 длин и 8 строк фиксированной ширины.
            constexpr int descriptionOffset = 4;
            constexpr int identificationAddressTableOffset = 4;
            constexpr int describedAddressTableOffset = 69;
            constexpr int fieldLengthsOffset = 109;
            constexpr int fieldNamesOffset = 117;
            constexpr int fieldCount = 8;
            constexpr int fieldNameWidth = 64;
            const bool hasDescription = payloadLength >= describedAddressTableOffset
                && byteAt(data, payloadOffset + descriptionOffset) <= fieldNameWidth;
            if (hasDescription) {
                int cursor = payloadOffset + descriptionOffset;
                if (!readFixedString(data, &cursor, fieldNameWidth,
                                     &calibration.identificationDescription,
                                     &recordError, payloadEnd)) {
                    result.error = QStringLiteral("Неверное описание страницы «%1».").arg(name);
                    return result;
                }
            }

            const int addressTableOffset = hasDescription
                ? describedAddressTableOffset : identificationAddressTableOffset;
            if (payloadLength < fieldNamesOffset + fieldCount * (fieldNameWidth + 1)) {
                result.warnings.append(QStringLiteral(
                    "У страницы «%1» неполная таблица полей; показано только название.").arg(name));
                result.calibrations.append(calibration);
                ++recordIndex;
                continue;
            }
            for (int slot = 0; slot < fieldCount; ++slot) {
                int fieldNameCursor = payloadOffset + fieldNamesOffset
                    + slot * (fieldNameWidth + 1);
                QString fieldName;
                if (!readFixedString(data, &fieldNameCursor, fieldNameWidth, &fieldName,
                                     &recordError, payloadEnd)) {
                    result.error = QStringLiteral("Неверная подпись поля в «%1».").arg(name);
                    return result;
                }
                if (fieldName.isEmpty())
                    continue;
                quint32 address = readU32(data, payloadOffset + addressTableOffset + slot * 4);
                if (!openOltProfile && slot == 0)
                    address ^= kJ7AddressXor;
                const int fieldLength = byteAt(data, payloadOffset + fieldLengthsOffset + slot);
                if (fieldLength <= 0)
                    continue;
                const bool relativeAddress = address > 0xFFFFu;
                calibration.identificationFields.append(
                    {fieldName, address, fieldLength, relativeAddress});
                if (!relativeAddress && address != 0 && address != 0xFFFFFFFFu)
                    calibration.valuesEditable = true;
            }

            result.calibrations.append(calibration);
            ++recordIndex;
            continue;
        }
        if (kind != 1 && kind != 2 && kind != 3) {
            ++recordIndex;
            continue;
        }
        if (payloadLength < 8) {
            result.error = QStringLiteral("У калибровки нет поля адреса.");
            return result;
        }

        Calibration calibration;
        calibration.name = name;
        calibration.identifier = QStringLiteral("J7_%1").arg(recordIndex);
        calibration.j7RecordIndex = recordIndex;
        calibration.cteIdentifier = readU32(data, payloadOffset);
        calibration.hasCteIdentifier = true;
        calibration.targetAddress = readU32(data, payloadOffset + 4);
        if (!openOltProfile)
            calibration.targetAddress ^= kJ7AddressXor;
        for (const auto &folder : folders)
            calibration.path.append(folder.second);

        const int valueOffset = payloadOffset + (openOltProfile ? 12 : 16);
        int valueConversionOffset = -1;
        if (kind == 3) {
            if (valueOffset + 34 > payloadEnd) {
                result.error = QStringLiteral("У scalar-записи отсутствует тип данных.");
                return result;
            }
            int cursor = valueOffset;
            if (!readFixedString(data, &cursor, 16, &calibration.valueAxisLabel,
                                 &recordError, payloadEnd)) {
                result.error = QStringLiteral("Некорректная единица scalar-записи CTM.");
                return result;
            }
            calibration.valueUnit = calibration.valueAxisLabel;
            calibration.rows = 1;
            calibration.columns = 1;
            calibration.j7ConstType = byteAt(data, cursor + 16);
            valueConversionOffset = cursor + 18;
        } else {
            int cursor = valueOffset;
            QString firstAxisLabel;
            QString valueAxisLabel;
            if (!readFixedString(data, &cursor, 32, &firstAxisLabel, &recordError, payloadEnd)
                || !readFixedString(data, &cursor, 32, &valueAxisLabel, &recordError, payloadEnd)) {
                result.error = QStringLiteral("Некорректное описание осей CTM.");
                return result;
            }
            calibration.xAxisLabel = firstAxisLabel;
            calibration.valueAxisLabel = valueAxisLabel;
            calibration.xAxisUnit = firstAxisLabel;
            calibration.valueUnit = valueAxisLabel;
            if (kind == 1) {
                if (!readFixedString(data, &cursor, 255, &calibration.xAxisReference,
                                     &recordError, payloadEnd)
                    || cursor + 2 > payloadEnd) {
                    result.error = QStringLiteral("Некорректная 1D-карта CTM.");
                    return result;
                }
                calibration.columns = readU16(data, cursor);
                calibration.rows = 1;
                double xStart = 0.0;
                double xEnd = 0.0;
                if (readF64(data, cursor + 4, &xStart)
                    && readF64(data, cursor + 12, &xEnd))
                    calibration.xAxisValues = uniformAxis(xStart, xEnd,
                                                          calibration.columns);
                const int constPosition = cursor + 38;
                if (constPosition >= payloadEnd) {
                    result.error = QStringLiteral("У 1D-карты отсутствует тип данных.");
                    return result;
                }
                calibration.j7ConstType = byteAt(data, constPosition);
                valueConversionOffset = constPosition + 4;
            } else {
                QString yAxisLabel;
                if (!readFixedString(data, &cursor, 32, &yAxisLabel, &recordError, payloadEnd)
                    || !readFixedString(data, &cursor, 255, &calibration.xAxisReference,
                                        &recordError, payloadEnd)
                    || !readFixedString(data, &cursor, 255, &calibration.yAxisReference,
                                        &recordError, payloadEnd)
                    || cursor + 5 > payloadEnd) {
                    result.error = QStringLiteral("Некорректная 2D-карта CTM.");
                    return result;
                }
                calibration.yAxisLabel = yAxisLabel;
                calibration.yAxisUnit = yAxisLabel;
                calibration.columns = readU16(data, cursor);
                calibration.rows = byteAt(data, cursor + 4);
                double xStart = 0.0;
                double xEnd = 0.0;
                double yStart = 0.0;
                double yEnd = 0.0;
                if (readF64(data, cursor + 5, &xStart)
                    && readF64(data, cursor + 13, &xEnd))
                    calibration.xAxisValues = uniformAxis(xStart, xEnd,
                                                          calibration.columns);
                if (readF64(data, cursor + 39, &yStart)
                    && readF64(data, cursor + 47, &yEnd))
                    calibration.yAxisValues = uniformAxis(yStart, yEnd,
                                                          calibration.rows);
                const int constPosition = cursor + 5 + 16 + 1 + 16 + 1 + 16 + 1;
                if (constPosition >= payloadEnd) {
                    result.error = QStringLiteral("У 2D-карты отсутствует тип данных.");
                    return result;
                }
                calibration.j7ConstType = byteAt(data, constPosition);
                valueConversionOffset = constPosition + 5;
            }
        }

        if (valueConversionOffset >= 0
            && valueConversionOffset + 5 * static_cast<int>(sizeof(double)) <= payloadEnd) {
            double conversion[5]{};
            bool valid = true;
            for (int index = 0; index < 5; ++index)
                valid = readF64(data, valueConversionOffset
                                    + index * static_cast<int>(sizeof(double)),
                                &conversion[index]) && valid;
            const double divisor = conversion[0];
            const double offset = conversion[1];
            const double reciprocalNumerator = conversion[2];
            const double scale = conversion[3];
            const double rawOffset = conversion[4];
            if (valid && divisor != 0.0 && reciprocalNumerator != 0.0) {
                calibration.valueConversionKnown = true;
                calibration.valueConversionReciprocal = true;
                calibration.valueConversionNumerator = reciprocalNumerator;
                calibration.valueConversionDenominator = divisor;
            } else if (valid && divisor != 0.0 && reciprocalNumerator == 0.0
                       && scale != 0.0) {
                calibration.valueScale = scale / divisor;
                calibration.valueOffset = -rawOffset * calibration.valueScale - offset;
                calibration.valueConversionKnown = std::isfinite(calibration.valueScale)
                    && std::isfinite(calibration.valueOffset)
                    && calibration.valueScale != 0.0;
            }
        }

        calibration.storage = j7Storage(calibration.j7ConstType);
        calibration.elementWidth = j7ElementWidth(calibration.j7ConstType);
        calibration.valuesEditable = calibration.storage != StorageKind::Unknown;
        if (calibration.rows <= 0 || calibration.columns <= 0
            || calibration.rows > 255 || calibration.columns > 255) {
            result.warnings.append(QStringLiteral("Калибровка «%1» имеет неподдерживаемые размеры.")
                                   .arg(name));
            calibration.valuesEditable = false;
        }
        if (calibration.storage == StorageKind::UInt16Separated) {
            if (name == QStringLiteral("Тарировка ДМРВ")
                && calibration.rows * calibration.columns == 256) {
                // Для этой записи CTM хранит служебный handle, а данные лежат в двух плоскостях.
                calibration.targetAddress = 0xA358u;
                calibration.valuesEditable = true;
            } else {
                calibration.valuesEditable = false;
                result.warnings.append(QStringLiteral(
                    "Для «%1» обнаружен раздельный 16-битный формат; его адресная схема не подтверждена.")
                    .arg(name));
            }
        }

        result.calibrations.append(calibration);
        ++recordIndex;
        if (offset <= recordStart) {
            result.error = QStringLiteral("Не удалось перейти к следующей записи CTM.");
            return result;
        }
    }

    if (result.calibrations.isEmpty())
        result.error = QStringLiteral("В карте не найдены записи калибровок.");
    return result;
}

MapReadResult CalibrationMapReader::readA2l(const QString &path)
{
    MapReadResult result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = file.errorString();
        return result;
    }
    const QString text = decodeA2l(file.readAll());

    const QRegularExpression hashExpression(
        QStringLiteral("^\\s*(?:LINKED_BIN_SHA256|CTP_EXPORT_BIN_SHA256)=([0-9A-Fa-f]{64})\\s*$"),
        QRegularExpression::MultilineOption);
    auto hashMatches = hashExpression.globalMatch(text);
    while (hashMatches.hasNext())
        result.expectedBinSha256.append(hashMatches.next().captured(1).toUpper());

    QHash<QString, StorageKind> layouts;
    const QRegularExpression layoutExpression(
        QStringLiteral("/begin\\s+RECORD_LAYOUT\\s+(\\S+)(.*?)/end\\s+RECORD_LAYOUT"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpression dataTypeExpression(
        QStringLiteral("\\bFNC_VALUES\\s+\\d+\\s+(UBYTE|SBYTE|UWORD|SWORD)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    auto layoutMatches = layoutExpression.globalMatch(text);
    while (layoutMatches.hasNext()) {
        const auto match = layoutMatches.next();
        const auto typeMatch = dataTypeExpression.match(match.captured(2));
        if (typeMatch.hasMatch()) {
            int width = 0;
            layouts.insert(match.captured(1), a2lStorage(typeMatch.captured(1).toUpper(), &width));
        }
    }

    QHash<QString, ValueConversion> conversions;
    const QRegularExpression conversionExpression(
        QStringLiteral("/begin\\s+COMPU_METHOD\\s+(\\S+)\\s+\"(?:\\\\.|[^\"])*\"\\s+"
                       "(IDENTICAL|RAT_FUNC)\\s+\\S+\\s+\"((?:\\\\.|[^\"])*)\""
                       "(.*?)/end\\s+COMPU_METHOD"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpression coefficientsExpression(
        QStringLiteral("\\bCOEFFS\\s+([-+0-9.eE]+)\\s+([-+0-9.eE]+)\\s+"
                       "([-+0-9.eE]+)\\s+([-+0-9.eE]+)\\s+([-+0-9.eE]+)\\s+"
                       "([-+0-9.eE]+)\\b"), QRegularExpression::CaseInsensitiveOption);
    auto conversionMatches = conversionExpression.globalMatch(text);
    while (conversionMatches.hasNext()) {
        const auto match = conversionMatches.next();
        ValueConversion conversion;
        conversion.unit = unescapeA2lString(match.captured(3));
        const QString type = match.captured(2).toUpper();
        if (type == QLatin1String("IDENTICAL")) {
            conversion.known = true;
        } else {
            const auto coefficients = coefficientsExpression.match(match.captured(4));
            if (coefficients.hasMatch()) {
                double values[6]{};
                bool valid = true;
                for (int index = 0; index < 6; ++index) {
                    bool ok = false;
                    values[index] = coefficients.captured(index + 1).toDouble(&ok);
                    valid = valid && ok;
                }
                if (valid && qFuzzyIsNull(values[0]) && qFuzzyIsNull(values[3])
                    && qFuzzyIsNull(values[4]) && !qFuzzyIsNull(values[5])) {
                    conversion.scale = values[1] / values[5];
                    conversion.offset = values[2] / values[5];
                    conversion.known = std::isfinite(conversion.scale)
                        && std::isfinite(conversion.offset);
                } else if (valid && qFuzzyIsNull(values[0])
                           && qFuzzyIsNull(values[1]) && qFuzzyIsNull(values[3])
                           && qFuzzyIsNull(values[5]) && !qFuzzyIsNull(values[2])
                           && !qFuzzyIsNull(values[4])) {
                    conversion.reciprocal = true;
                    conversion.numerator = values[2];
                    conversion.denominator = values[4];
                    conversion.known = true;
                }
            }
        }
        conversions.insert(match.captured(1), conversion);
    }

    const bool bigEndian = QRegularExpression(
        QStringLiteral("\\bBYTE_ORDER\\s+MSB_FIRST\\b"),
        QRegularExpression::CaseInsensitiveOption).match(text).hasMatch();
    const QRegularExpression characteristicExpression(
        QStringLiteral("/begin\\s+CHARACTERISTIC\\s+(\\S+)\\s+\"((?:\\\\.|[^\"])*)\"\\s+"
                       "(VALUE|CURVE|MAP)\\s+(0x[0-9A-Fa-f]+|[0-9]+)\\s+(\\S+)\\s+"
                       "\\S+\\s+(\\S+)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression axisPointsExpression(
        QStringLiteral("\\bFIX_AXIS_PAR_DIST\\s+[-+0-9.eE]+\\s+[-+0-9.eE]+\\s+(\\d+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression axisBlockExpression(
        QStringLiteral("/begin\\s+AXIS_DESCR\\b(.*?)/end\\s+AXIS_DESCR"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpression bitMaskExpression(
        QStringLiteral("\\bBIT_MASK\\s+(0x[0-9A-Fa-f]+|[0-9]+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression recordIndexExpression(QStringLiteral("(?:^|_)CAL_(\\d+)_"),
                                                    QRegularExpression::CaseInsensitiveOption);

    auto characteristicMatches = characteristicExpression.globalMatch(text);
    while (characteristicMatches.hasNext()) {
        const auto match = characteristicMatches.next();
        const QString identifier = match.captured(1);
        const QString kind = match.captured(3).toUpper();
        const QString recordLayout = match.captured(5);
        if (kind != QLatin1String("VALUE") && kind != QLatin1String("CURVE")
            && kind != QLatin1String("MAP"))
            continue;

        const int blockEnd = text.indexOf(QStringLiteral("/end CHARACTERISTIC"),
                                          match.capturedEnd(), Qt::CaseInsensitive);
        if (blockEnd < 0) {
            result.warnings.append(QStringLiteral("Не закрыта характеристика %1.").arg(identifier));
            continue;
        }
        const QString body = text.mid(match.capturedEnd(), blockEnd - match.capturedEnd());

        quint32 address = 0;
        if (!parseNumber(match.captured(4), &address)) {
            result.warnings.append(QStringLiteral("Неверный адрес у %1.").arg(identifier));
            continue;
        }
        if (!layouts.contains(recordLayout)) {
            result.warnings.append(QStringLiteral("Неизвестный RECORD_LAYOUT %1 у %2.")
                                   .arg(recordLayout, identifier));
            continue;
        }

        Calibration calibration;
        calibration.identifier = identifier;
        calibration.name = unescapeA2lString(match.captured(2));
        calibration.targetAddress = address;
        calibration.storage = layouts.value(recordLayout);
        calibration.hasA2lType = calibration.storage != StorageKind::Unknown;
        calibration.valuesEditable = calibration.hasA2lType;
        const ValueConversion valueConversion = conversions.value(match.captured(6));
        calibration.valueUnit = valueConversion.unit;
        calibration.valueScale = valueConversion.scale;
        calibration.valueOffset = valueConversion.offset;
        calibration.valueConversionKnown = valueConversion.known;
        calibration.valueConversionReciprocal = valueConversion.reciprocal;
        calibration.valueConversionNumerator = valueConversion.numerator;
        calibration.valueConversionDenominator = valueConversion.denominator;
        if (bitMaskExpression.match(body).hasMatch()) {
            calibration.valuesEditable = false;
            result.warnings.append(QStringLiteral(
                "Флаг %1 отображён без редактирования: поддержка BIT_MASK ещё не добавлена.")
                .arg(identifier));
        }
        calibration.elementWidth =
            (calibration.storage == StorageKind::UInt8 || calibration.storage == StorageKind::Int8)
                ? 1 : 2;
        if (bigEndian && calibration.elementWidth == 2) {
            if (calibration.storage == StorageKind::UInt16LittleEndian)
                calibration.storage = StorageKind::UInt16BigEndian;
            else if (calibration.storage == StorageKind::Int16LittleEndian)
                calibration.storage = StorageKind::Int16BigEndian;
        }

        if (kind == QLatin1String("CURVE") || kind == QLatin1String("MAP")) {
            QVector<int> axes;
            QVector<QVector<double>> coordinates;
            auto axisMatches = axisBlockExpression.globalMatch(body);
            while (axisMatches.hasNext()) {
                const QString axisBody = axisMatches.next().captured(1);
                const auto pointMatch = axisPointsExpression.match(axisBody);
                if (pointMatch.hasMatch())
                    axes.append(pointMatch.captured(1).toInt());
                else {
                    const QRegularExpression listCountExpression(
                        QStringLiteral("\\bFIX_AXIS_PAR_LIST\\s+([^\\r\\n]+)"),
                        QRegularExpression::CaseInsensitiveOption);
                    const auto listMatch = listCountExpression.match(axisBody);
                    const int count = listMatch.hasMatch()
                        ? listMatch.captured(1).split(
                            QRegularExpression(QStringLiteral("\\s+")),
                            Qt::SkipEmptyParts).size() : 0;
                    axes.append(count);
                }
                QString axisUnit;
                QString axisReference;
                coordinates.append(readAxisCoordinates(axisBody, conversions,
                                                        &axisUnit, &axisReference));
                if (axes.size() == 1) {
                    calibration.xAxisUnit = axisUnit;
                    calibration.xAxisReference = axisReference;
                } else if (axes.size() == 2) {
                    calibration.yAxisUnit = axisUnit;
                    calibration.yAxisReference = axisReference;
                }
            }
            if (axes.isEmpty() || (kind == QLatin1String("MAP") && axes.size() < 2)) {
                result.warnings.append(QStringLiteral("У %1 отсутствуют размеры осей.").arg(identifier));
                calibration.valuesEditable = false;
            } else if (kind == QLatin1String("CURVE")) {
                calibration.rows = 1;
                calibration.columns = axes.at(0);
                if (!coordinates.isEmpty() && coordinates.at(0).size() == calibration.columns)
                    calibration.xAxisValues = coordinates.at(0);
            } else {
                calibration.columns = axes.at(0);
                calibration.rows = axes.at(1);
                if (coordinates.size() > 0 && coordinates.at(0).size() == calibration.columns)
                    calibration.xAxisValues = coordinates.at(0);
                if (coordinates.size() > 1 && coordinates.at(1).size() == calibration.rows)
                    calibration.yAxisValues = coordinates.at(1);
            }
        }
        if (calibration.rows <= 0 || calibration.columns <= 0
            || calibration.rows > 255 || calibration.columns > 255) {
            calibration.valuesEditable = false;
            result.warnings.append(QStringLiteral("Размеры %1 не поддерживаются.").arg(identifier));
        }

        const auto recordIndexMatch = recordIndexExpression.match(identifier);
        if (recordIndexMatch.hasMatch())
            calibration.j7RecordIndex = recordIndexMatch.captured(1).toInt();
        result.calibrations.append(calibration);
    }

    if (result.calibrations.isEmpty())
        result.error = QStringLiteral("В A2L не найдены поддерживаемые CHARACTERISTIC.");
    return result;
}

void CalibrationMapReader::resolveRuntimeAxes(QVector<Calibration> &calibrations,
                                              const QByteArray &binary)
{
    for (Calibration &calibration : calibrations) {
        if (!usableAxis(calibration.xAxisValues, calibration.columns)) {
            calibration.xAxisValues.clear();
            calibration.xAxisValues = runtimeAxis(
                calibration.xAxisReference, calibration.columns, binary);
        }
        if (!usableAxis(calibration.yAxisValues, calibration.rows)) {
            calibration.yAxisValues.clear();
            calibration.yAxisValues = runtimeAxis(
                calibration.yAxisReference, calibration.rows, binary);
        }
    }
}

}
