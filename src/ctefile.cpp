#include "ctefile.h"

#include <QFile>
#include <QMap>
#include <QRegularExpression>
#include <QStringList>
#include <QTextCodec>

#include <algorithm>
#include <cmath>
#include <utility>

namespace openj7 {
namespace {

bool parseNumber(QString text, double *value)
{
    if (!value)
        return false;
    text = text.trimmed();
    text.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double parsed = text.toDouble(&ok);
    if (!ok || !std::isfinite(parsed))
        return false;
    *value = parsed;
    return true;
}

QString formatNumber(double value)
{
    return QString::number(value, 'g', 12).replace(QLatin1Char('.'), QLatin1Char(','));
}

bool hasLineBreak(const QString &text)
{
    return text.contains(QLatin1Char('\r')) || text.contains(QLatin1Char('\n'));
}

bool parseRecord(const QStringList &lines, quint32 identifier, int recordNumber,
                 CteCalibration *calibration, QString *error)
{
    if (!calibration)
        return false;

    static const QRegularExpression numericEntry(
        QStringLiteral("^X([1-9][0-9]*)(?:Z([1-9][0-9]*))?=(.*)$"));
    static const QRegularExpression flagEntry(
        QStringLiteral("^(\\d{4}\\s*-\\s*.+?)\\s*=\\s*([01])$"));
    QMap<int, double> numericValues;
    QVector<CteFlag> flags;
    QString name;
    bool isMatrix = false;
    bool hasScalar = false;
    double scalarValue = 0.0;
    int maxColumn = 0;
    int maxRow = 0;

    auto reject = [error, recordNumber](const QString &message) {
        if (error)
            *error = QStringLiteral("Запись %1: %2").arg(recordNumber).arg(message);
        return false;
    };

    for (const QString &sourceLine : lines) {
        const QString line = sourceLine.trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith(QStringLiteral("Name="), Qt::CaseInsensitive)) {
            name = line.mid(5).trimmed();
            continue;
        }
        if (line.startsWith(QStringLiteral("Const="), Qt::CaseInsensitive)) {
            if (!numericValues.isEmpty() || !flags.isEmpty() || hasScalar)
                return reject(QStringLiteral("смешаны scalar и табличные данные."));
            if (!parseNumber(line.mid(6), &scalarValue))
                return reject(QStringLiteral("неверное значение Const."));
            hasScalar = true;
            continue;
        }

        const auto numericMatch = numericEntry.match(line);
        if (numericMatch.hasMatch()) {
            if (!flags.isEmpty() || hasScalar)
                return reject(QStringLiteral("смешаны разные виды данных."));
            const int column = numericMatch.captured(1).toInt();
            const bool matrixEntry = numericMatch.captured(2).size() > 0;
            const int row = matrixEntry ? numericMatch.captured(2).toInt() : 1;
            if (column > 255 || row > 255 || (isMatrix && !matrixEntry)
                || (!numericValues.isEmpty() && !isMatrix && matrixEntry))
                return reject(QStringLiteral("неподдерживаемая размерность X/Z."));
            isMatrix = isMatrix || matrixEntry;
            double value = 0.0;
            if (!parseNumber(numericMatch.captured(3), &value))
                return reject(QStringLiteral("неверное числовое значение."));
            const int index = (row - 1) * 256 + column - 1;
            if (numericValues.contains(index))
                return reject(QStringLiteral("повторяется индекс X/Z."));
            numericValues.insert(index, value);
            maxColumn = qMax(maxColumn, column);
            maxRow = qMax(maxRow, row);
            continue;
        }

        const auto flagMatch = flagEntry.match(line);
        if (flagMatch.hasMatch()) {
            if (!numericValues.isEmpty() || hasScalar)
                return reject(QStringLiteral("смешаны флаги и числовые данные."));
            const QString label = flagMatch.captured(1).trimmed();
            if (label.isEmpty())
                return reject(QStringLiteral("у флага отсутствует подпись."));
            const auto existing = std::find_if(flags.cbegin(), flags.cend(),
                [&label](const CteFlag &flag) { return flag.label == label; });
            if (existing != flags.cend())
                return reject(QStringLiteral("повторяется подпись флага «%1».").arg(label));
            flags.append({label, flagMatch.captured(2) == QLatin1String("1")});
            continue;
        }

        return reject(QStringLiteral("неизвестная строка «%1».").arg(line));
    }

    calibration->identifier = identifier;
    calibration->name = name.isEmpty() ? CteFile::identifierText(identifier) : name;
    if (!flags.isEmpty()) {
        calibration->recordKind = CalibrationRecordKind::Flags;
        calibration->rows = 1;
        calibration->columns = flags.size();
        calibration->flags = std::move(flags);
        return true;
    }
    if (hasScalar) {
        calibration->recordKind = CalibrationRecordKind::Numeric;
        calibration->rows = 1;
        calibration->columns = 1;
        calibration->values = {scalarValue};
        return true;
    }
    if (numericValues.isEmpty())
        return reject(QStringLiteral("нет значений калибровки."));

    calibration->recordKind = CalibrationRecordKind::Numeric;
    calibration->rows = isMatrix ? maxRow : 1;
    calibration->columns = maxColumn;
    const int valueCount = calibration->rows * calibration->columns;
    if (numericValues.size() != valueCount)
        return reject(QStringLiteral("индексы X/Z содержат пропуски."));
    calibration->values.resize(valueCount);
    for (auto it = numericValues.cbegin(); it != numericValues.cend(); ++it) {
        const int row = it.key() / 256;
        const int column = it.key() % 256;
        if (row >= calibration->rows || column >= calibration->columns)
            return reject(QStringLiteral("индекс X/Z выходит за размерность записи."));
        calibration->values[row * calibration->columns + column] = it.value();
    }
    return true;
}

}

CteReadResult CteFile::read(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {{}, file.errorString()};
    return parse(file.readAll());
}

CteReadResult CteFile::parse(const QByteArray &data)
{
    CteReadResult result;
    QTextCodec *codec = QTextCodec::codecForName("Windows-1251");
    if (!codec) {
        result.error = QStringLiteral("Кодировка Windows-1251 недоступна.");
        return result;
    }
    QString text = codec->toUnicode(data);
    if (!text.isEmpty() && text.front() == QChar::ByteOrderMark)
        text.remove(0, 1);

    static const QRegularExpression recordHeader(
        QStringLiteral("^\\s*\\[([0-9A-Fa-f]{8})\\]\\s*$"));
    const QStringList lines = text.split(QRegularExpression(QStringLiteral("\\r\\n|\\n|\\r")));
    QStringList recordLines;
    quint32 recordIdentifier = 0;
    bool haveRecord = false;
    int recordNumber = 0;
    auto finishRecord = [&result, &recordLines, &recordIdentifier, &recordNumber,
                         &haveRecord] {
        if (!haveRecord)
            return true;
        CteCalibration calibration;
        if (!parseRecord(recordLines, recordIdentifier, recordNumber, &calibration,
                         &result.error))
            return false;
        result.calibrations.append(std::move(calibration));
        recordLines.clear();
        return true;
    };

    for (const QString &line : lines) {
        const auto match = recordHeader.match(line);
        if (match.hasMatch()) {
            if (!finishRecord())
                return result;
            bool ok = false;
            recordIdentifier = match.captured(1).toUInt(&ok, 16);
            if (!ok) {
                result.error = QStringLiteral("Неверный ID CTE в записи %1.")
                    .arg(recordNumber + 1);
                return result;
            }
            ++recordNumber;
            haveRecord = true;
            recordLines.clear();
            continue;
        }
        if (!haveRecord && line.trimmed().isEmpty())
            continue;
        if (!haveRecord) {
            result.error = QStringLiteral("До первого ID CTE обнаружен текст.");
            return result;
        }
        recordLines.append(line);
    }
    if (!finishRecord())
        return result;
    if (result.calibrations.isEmpty())
        result.error = QStringLiteral("Файл .cte не содержит калибровок.");
    return result;
}

QByteArray CteFile::serialize(const CteCalibration &calibration, QString *error)
{
    auto reject = [error](const QString &message) {
        if (error)
            *error = message;
        return QByteArray();
    };
    if (hasLineBreak(calibration.name))
        return reject(QStringLiteral("Имя калибровки содержит перевод строки."));

    QStringList lines{QStringLiteral("[%1]").arg(identifierText(calibration.identifier))};
    if (calibration.recordKind != CalibrationRecordKind::Flags
        && !calibration.name.isEmpty())
        lines.append(QStringLiteral("Name=%1").arg(calibration.name));
    if (calibration.recordKind == CalibrationRecordKind::Flags) {
        if (calibration.flags.isEmpty())
            return reject(QStringLiteral("У страницы флагов нет подписанных элементов."));
        for (const CteFlag &flag : calibration.flags) {
            if (flag.label.trimmed().isEmpty() || hasLineBreak(flag.label))
                return reject(QStringLiteral("У флага некорректная подпись."));
            lines.append(QStringLiteral("%1=%2").arg(flag.label.trimmed(),
                                                      flag.enabled ? QStringLiteral("1")
                                                                   : QStringLiteral("0")));
        }
    } else {
        if (calibration.rows <= 0 || calibration.columns <= 0
            || calibration.rows > 255 || calibration.columns > 255
            || calibration.values.size() != calibration.rows * calibration.columns)
            return reject(QStringLiteral("Размеры или число значений калибровки неверны."));
        if (calibration.rows == 1 && calibration.columns == 1) {
            lines.append(QStringLiteral("Const=%1").arg(formatNumber(calibration.values.first())));
        } else if (calibration.rows == 1) {
            for (int column = 0; column < calibration.columns; ++column)
                lines.append(QStringLiteral("X%1=%2").arg(column + 1)
                    .arg(formatNumber(calibration.values.at(column))));
        } else {
            for (int row = 0; row < calibration.rows; ++row) {
                for (int column = 0; column < calibration.columns; ++column) {
                    lines.append(QStringLiteral("X%1Z%2=%3").arg(column + 1).arg(row + 1)
                        .arg(formatNumber(calibration.values.at(
                            row * calibration.columns + column))));
                }
            }
        }
    }

    const QString text = lines.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n");
    QTextCodec *codec = QTextCodec::codecForName("Windows-1251");
    if (!codec || !codec->canEncode(text))
        return reject(QStringLiteral("Имя или подписи нельзя записать в Windows-1251."));
    return codec->fromUnicode(text);
}

QString CteFile::identifierText(quint32 identifier)
{
    return QStringLiteral("%1").arg(identifier, 8, 16, QLatin1Char('0')).toUpper();
}

}
