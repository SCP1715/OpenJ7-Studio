#include "calibrationmapreader.h"

#include <QFile>
#include <QRegularExpression>
#include <QTextCodec>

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
        calibration.targetAddress = readU32(data, payloadOffset + 4);
        if (!openOltProfile)
            calibration.targetAddress ^= kJ7AddressXor;
        for (const auto &folder : folders)
            calibration.path.append(folder.second);

        const int valueOffset = payloadOffset + (openOltProfile ? 12 : 16);
        if (kind == 3) {
            if (valueOffset + 34 > payloadEnd) {
                result.error = QStringLiteral("У scalar-записи отсутствует тип данных.");
                return result;
            }
            calibration.rows = 1;
            calibration.columns = 1;
            calibration.j7ConstType = byteAt(data, valueOffset + 33);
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
            if (kind == 1) {
                QString ignored;
                if (!readFixedString(data, &cursor, 255, &ignored, &recordError, payloadEnd)
                    || cursor + 2 > payloadEnd) {
                    result.error = QStringLiteral("Некорректная 1D-карта CTM.");
                    return result;
                }
                calibration.columns = readU16(data, cursor);
                calibration.rows = 1;
                const int constPosition = cursor + 38;
                if (constPosition >= payloadEnd) {
                    result.error = QStringLiteral("У 1D-карты отсутствует тип данных.");
                    return result;
                }
                calibration.j7ConstType = byteAt(data, constPosition);
            } else {
                QString yAxisLabel;
                QString ignored;
                if (!readFixedString(data, &cursor, 32, &yAxisLabel, &recordError, payloadEnd)
                    || !readFixedString(data, &cursor, 255, &ignored, &recordError, payloadEnd)
                    || !readFixedString(data, &cursor, 255, &ignored, &recordError, payloadEnd)
                    || cursor + 5 > payloadEnd) {
                    result.error = QStringLiteral("Некорректная 2D-карта CTM.");
                    return result;
                }
                calibration.yAxisLabel = yAxisLabel;
                calibration.columns = readU16(data, cursor);
                calibration.rows = byteAt(data, cursor + 4);
                const int constPosition = cursor + 5 + 16 + 1 + 16 + 1 + 16 + 1;
                if (constPosition >= payloadEnd) {
                    result.error = QStringLiteral("У 2D-карты отсутствует тип данных.");
                    return result;
                }
                calibration.j7ConstType = byteAt(data, constPosition);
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

    const bool bigEndian = QRegularExpression(
        QStringLiteral("\\bBYTE_ORDER\\s+MSB_FIRST\\b"),
        QRegularExpression::CaseInsensitiveOption).match(text).hasMatch();
    const QRegularExpression characteristicExpression(
        QStringLiteral("/begin\\s+CHARACTERISTIC\\s+(\\S+)\\s+\"((?:\\\\.|[^\"])*)\"\\s+"
                       "(VALUE|CURVE|MAP)\\s+(0x[0-9A-Fa-f]+|[0-9]+)\\s+(\\S+)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression axisPointsExpression(
        QStringLiteral("\\bFIX_AXIS_PAR_DIST\\s+[-+0-9.eE]+\\s+[-+0-9.eE]+\\s+(\\d+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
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
            auto axisMatches = axisPointsExpression.globalMatch(body);
            while (axisMatches.hasNext())
                axes.append(axisMatches.next().captured(1).toInt());
            if (axes.isEmpty() || (kind == QLatin1String("MAP") && axes.size() < 2)) {
                result.warnings.append(QStringLiteral("У %1 отсутствуют размеры осей.").arg(identifier));
                calibration.valuesEditable = false;
            } else if (kind == QLatin1String("CURVE")) {
                calibration.rows = 1;
                calibration.columns = axes.at(0);
            } else {
                calibration.columns = axes.at(0);
                calibration.rows = axes.at(1);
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

}
