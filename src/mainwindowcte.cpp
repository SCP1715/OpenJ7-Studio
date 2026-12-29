#include "mainwindow.h"

#include "ctefile.h"

#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QInputDialog>
#include <QMap>
#include <QMessageBox>
#include <QSaveFile>
#include <QSpinBox>
#include <QStatusBar>
#include <QTreeWidget>
#include <QtMath>

#include <cmath>
#include <limits>

namespace {

bool cteTargetCanBeExported(const openj7::Calibration &calibration)
{
    if (!calibration.valuesEditable
        || (calibration.recordKind != openj7::CalibrationRecordKind::Numeric
            && calibration.recordKind != openj7::CalibrationRecordKind::Flags))
        return false;
    if (calibration.recordKind == openj7::CalibrationRecordKind::Flags)
        return !calibration.flagAddresses.isEmpty() && !calibration.flagLabels.isEmpty();
    return calibration.elementWidth > 0
        && calibration.storage != openj7::StorageKind::Unknown
        && calibration.rows > 0 && calibration.columns > 0;
}

bool cteStorageRange(openj7::StorageKind storage, qint64 *minimum, qint64 *maximum)
{
    if (!minimum || !maximum)
        return false;
    switch (storage) {
    case openj7::StorageKind::UInt8:
        *minimum = 0;
        *maximum = 0xFF;
        return true;
    case openj7::StorageKind::Int8:
        *minimum = -0x80;
        *maximum = 0x7F;
        return true;
    case openj7::StorageKind::UInt16LittleEndian:
    case openj7::StorageKind::UInt16BigEndian:
    case openj7::StorageKind::UInt16Separated:
        *minimum = 0;
        *maximum = 0xFFFF;
        return true;
    case openj7::StorageKind::Int16LittleEndian:
    case openj7::StorageKind::Int16BigEndian:
        *minimum = -0x8000;
        *maximum = 0x7FFF;
        return true;
    case openj7::StorageKind::Unknown:
        return false;
    }
    return false;
}

QString cteShape(const openj7::CteCalibration &calibration)
{
    if (calibration.recordKind == openj7::CalibrationRecordKind::Flags)
        return QStringLiteral("флаги, %1 элементов").arg(calibration.flags.size());
    if (calibration.rows == 1 && calibration.columns == 1)
        return QStringLiteral("scalar");
    return QStringLiteral("%1 × %2").arg(calibration.rows).arg(calibration.columns);
}

bool saveCteAppend(const QString &path, const QByteArray &record, QString *error)
{
    QByteArray contents;
    if (QFileInfo::exists(path)) {
        QFile source(path);
        if (!source.open(QIODevice::ReadOnly)) {
            if (error)
                *error = source.errorString();
            return false;
        }
        contents = source.readAll();
        if (!contents.trimmed().isEmpty()) {
            const auto parsed = openj7::CteFile::parse(contents);
            if (!parsed.ok()) {
                if (error)
                    *error = QStringLiteral("Существующий файл не распознан как CTE: %1")
                        .arg(parsed.error);
                return false;
            }
            if (!contents.endsWith('\n'))
                contents.append("\r\n");
            contents.append("\r\n");
        }
    }
    contents.append(record);

    QSaveFile destination(path);
    if (!destination.open(QIODevice::WriteOnly)
        || destination.write(contents) != contents.size()
        || !destination.commit()) {
        if (error)
            *error = destination.errorString();
        return false;
    }
    return true;
}

}

void MainWindow::exportCalibrationToCte()
{
    if (!document_.isOpen() || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    if (!cteTargetCanBeExported(calibration)) {
        QMessageBox::warning(this, QStringLiteral("Калибровка не экспортирована"),
            QStringLiteral("Для этой записи не удалось определить поддерживаемые данные."));
        return;
    }
    if (!calibration.hasCteIdentifier) {
        QMessageBox::warning(this, QStringLiteral("Нет CTE ID"),
            QStringLiteral("В A2L нет CTE ID. Для экспорта откройте соответствующую карту .j7."));
        return;
    }

    openj7::CteCalibration output;
    output.identifier = calibration.cteIdentifier;
    output.name = calibration.name;
    output.recordKind = calibration.recordKind;
    output.rows = calibration.rows;
    output.columns = calibration.columns;

    if (calibration.recordKind == openj7::CalibrationRecordKind::Numeric) {
        const int count = calibration.rows * calibration.columns;
        output.values.reserve(count);
        for (int index = 0; index < count; ++index) {
            qint64 rawValue = 0;
            QString error;
            if (!document_.readCell(cellOffset(calibration, index),
                                    calibration.elementWidth, calibration.storage,
                                    &rawValue, nullptr, &error)) {
                QMessageBox::warning(this, QStringLiteral("Калибровка не прочитана"), error);
                return;
            }
            double value = static_cast<double>(rawValue);
            if (calibration.hasUsableValueConversion()
                && !calibration.rawToPhysical(static_cast<double>(rawValue), &value)) {
                QMessageBox::warning(this, QStringLiteral("Калибровка не экспортирована"),
                    QStringLiteral("Не удалось перевести ячейку %1 в физические единицы.")
                        .arg(index + 1));
                return;
            }
            output.values.append(value);
        }
    } else {
        const quint64 base = static_cast<quint64>(binaryBase_->value());
        for (int slot = 0; slot < calibration.flagAddresses.size(); ++slot) {
            const quint32 address = calibration.flagAddresses.at(slot);
            if (address == 0 || address == 0xFFFFFFFFu)
                continue;
            const quint32 imageAddress = openj7::binaryImageAddress(address);
            if (imageAddress < base) {
                QMessageBox::warning(this, QStringLiteral("Флаг не прочитан"),
                    QStringLiteral("Адрес флага выходит за базовый адрес BIN."));
                return;
            }
            const quint64 offset = calibration.binarySegmentOffset + imageAddress - base;
            qint64 byteValue = 0;
            QString error;
            if (!document_.readCell(offset, 1, openj7::StorageKind::UInt8,
                                    &byteValue, nullptr, &error)) {
                QMessageBox::warning(this, QStringLiteral("Флаг не прочитан"), error);
                return;
            }
            for (int bit = 0; bit < 8; ++bit) {
                const int labelIndex = slot * 8 + bit;
                if (labelIndex >= calibration.flagLabels.size())
                    continue;
                const QString label = calibration.flagLabels.at(labelIndex).trimmed();
                if (label.isEmpty())
                    continue;
                output.flags.append({label, (byteValue & (1 << bit)) != 0});
            }
        }
    }

    QString serializationError;
    const QByteArray record = openj7::CteFile::serialize(output, &serializationError);
    if (record.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Калибровка не экспортирована"),
                             serializationError);
        return;
    }

    QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Экспорт калибровки в CTE"),
        QFileInfo(document_.path()).dir().filePath(calibration.name + QStringLiteral(".cte")),
        QStringLiteral("Файлы CTE (*.cte);;Все файлы (*.*)"), nullptr,
        QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().isEmpty())
        path += QStringLiteral(".cte");

    QString error;
    if (!saveCteAppend(path, record, &error)) {
        QMessageBox::warning(this, QStringLiteral("Файл CTE не сохранён"), error);
        return;
    }
    statusBar()->showMessage(QStringLiteral("Калибровка «%1» дописана в %2")
        .arg(calibration.name, QFileInfo(path).fileName()), 5000);
}

void MainWindow::importCalibrationFromCte()
{
    if (!document_.isOpen() || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto target = visibleCalibrations_.at(activeCalibrationIndex_);
    if (target.recordKind != openj7::CalibrationRecordKind::Numeric
        && target.recordKind != openj7::CalibrationRecordKind::Flags) {
        QMessageBox::warning(this, QStringLiteral("Калибровка не импортирована"),
            QStringLiteral("Импорт CTE поддерживает числовые калибровки и страницы флагов."));
        return;
    }

    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Импорт калибровки из CTE"),
        QFileInfo(document_.path()).absolutePath(),
        QStringLiteral("Файлы CTE (*.cte);;Все файлы (*.*)"));
    if (path.isEmpty())
        return;
    const auto source = openj7::CteFile::read(path);
    if (!source.ok()) {
        QMessageBox::warning(this, QStringLiteral("Файл CTE не прочитан"), source.error);
        return;
    }

    QVector<int> matchingIndices;
    if (target.hasCteIdentifier) {
        for (int index = 0; index < source.calibrations.size(); ++index) {
            if (source.calibrations.at(index).identifier == target.cteIdentifier)
                matchingIndices.append(index);
        }
    }

    QVector<int> candidates;
    QString prompt;
    if (matchingIndices.size() == 1) {
        candidates.append(matchingIndices.first());
    } else if (matchingIndices.size() > 1) {
        candidates = matchingIndices;
        prompt = QStringLiteral("В файле несколько записей с этим ID. Выберите нужную версию:");
    } else {
        for (int index = 0; index < source.calibrations.size(); ++index)
            candidates.append(index);
        if (matchingIndices.isEmpty()) {
            prompt = target.hasCteIdentifier
                ? QStringLiteral("Калибровка с ID [%1] не найдена. Выберите запись из файла:")
                    .arg(openj7::CteFile::identifierText(target.cteIdentifier))
                : QStringLiteral("Для текущей карты нет CTE ID. Выберите запись из файла:");
        }
    }

    int sourceIndex = candidates.first();
    if (matchingIndices.size() != 1) {
        QStringList labels;
        labels.reserve(candidates.size());
        int initialIndex = 0;
        for (int index = 0; index < candidates.size(); ++index) {
            const int recordIndex = candidates.at(index);
            const auto &entry = source.calibrations.at(recordIndex);
            labels.append(QStringLiteral("%1 — [%2] — %3 — запись %4")
                .arg(entry.name, openj7::CteFile::identifierText(entry.identifier),
                     cteShape(entry)).arg(recordIndex + 1));
            if (recordIndex == candidates.last())
                initialIndex = index;
        }
        bool accepted = false;
        const QString selected = QInputDialog::getItem(
            this, QStringLiteral("Выбор калибровки CTE"), prompt, labels,
            initialIndex, false, &accepted);
        if (!accepted)
            return;
        const int selectedPosition = labels.indexOf(selected);
        if (selectedPosition < 0)
            return;
        sourceIndex = candidates.at(selectedPosition);
    }
    const auto &entry = source.calibrations.at(sourceIndex);

    if (!target.valuesEditable || (target.hasA2lType && !binaryMatchesA2l(target))) {
        QMessageBox::warning(this, QStringLiteral("Калибровка только для чтения"),
            QStringLiteral("Основная калибровка не прошла проверку типа или BIN."));
        return;
    }
    if (target.recordKind != entry.recordKind) {
        QMessageBox::warning(this, QStringLiteral("Типы калибровок различаются"),
            QStringLiteral("В файле выбрана запись другого типа."));
        return;
    }

    if (target.recordKind == openj7::CalibrationRecordKind::Numeric) {
        if (target.rows != entry.rows || target.columns != entry.columns) {
            QMessageBox::warning(this, QStringLiteral("Размеры калибровок различаются"),
                QStringLiteral("В CTE: %1 × %2; в BIN: %3 × %4.")
                    .arg(entry.rows).arg(entry.columns)
                    .arg(target.rows).arg(target.columns));
            return;
        }
        qint64 minimum = 0;
        qint64 maximum = 0;
        if (!cteStorageRange(target.storage, &minimum, &maximum)) {
            QMessageBox::warning(this, QStringLiteral("Неизвестный тип данных"),
                QStringLiteral("Нельзя безопасно записать значения в этот формат BIN."));
            return;
        }
        QVector<QPair<int, qint64>> changes;
        changes.reserve(entry.values.size());
        for (int index = 0; index < entry.values.size(); ++index) {
            double rawValue = entry.values.at(index);
            if (target.hasUsableValueConversion()
                && !target.physicalToRaw(entry.values.at(index), &rawValue)) {
                QMessageBox::warning(this, QStringLiteral("Значение не преобразовано"),
                    QStringLiteral("Не удалось преобразовать ячейку %1 в код BIN.")
                        .arg(index + 1));
                return;
            }
            if (!std::isfinite(rawValue)
                || rawValue < static_cast<double>(minimum) - 0.5
                || rawValue > static_cast<double>(maximum) + 0.5) {
                QMessageBox::warning(this, QStringLiteral("Значение вне диапазона BIN"),
                    QStringLiteral("Ячейка %1 после преобразования выходит за диапазон хранения.")
                        .arg(index + 1));
                return;
            }
            const qint64 rounded = qRound64(rawValue);
            if (rounded < minimum || rounded > maximum) {
                QMessageBox::warning(this, QStringLiteral("Значение вне диапазона BIN"),
                    QStringLiteral("Ячейка %1 после округления выходит за диапазон хранения.")
                        .arg(index + 1));
                return;
            }
            changes.append(qMakePair(index, rounded));
        }
        if (!writeCalibrationRawValues(changes))
            return;
    } else {
        QHash<QString, bool> sourceFlags;
        for (const auto &flag : entry.flags)
            sourceFlags.insert(flag.label.trimmed(), flag.enabled);
        int targetFlagCount = 0;
        for (const QString &label : target.flagLabels) {
            if (!label.trimmed().isEmpty())
                ++targetFlagCount;
        }
        if (targetFlagCount != sourceFlags.size()) {
            QMessageBox::warning(this, QStringLiteral("Наборы флагов различаются"),
                QStringLiteral("Число подписанных флагов в BIN и CTE не совпадает."));
            return;
        }

        QMap<quint64, quint8> updatedBytes;
        const quint64 base = static_cast<quint64>(binaryBase_->value());
        for (int slot = 0; slot < target.flagAddresses.size(); ++slot) {
            const quint32 address = target.flagAddresses.at(slot);
            for (int bit = 0; bit < 8; ++bit) {
                const int labelIndex = slot * 8 + bit;
                if (labelIndex >= target.flagLabels.size())
                    continue;
                const QString label = target.flagLabels.at(labelIndex).trimmed();
                if (label.isEmpty())
                    continue;
                if (!sourceFlags.contains(label)) {
                    QMessageBox::warning(this, QStringLiteral("Флаг не найден в CTE"),
                        QStringLiteral("В файле нет флага «%1».").arg(label));
                    return;
                }
                if (address == 0 || address == 0xFFFFFFFFu) {
                    QMessageBox::warning(this, QStringLiteral("Адрес флага недоступен"),
                        QStringLiteral("Для флага «%1» нет адреса в BIN.").arg(label));
                    return;
                }
                const quint32 imageAddress = openj7::binaryImageAddress(address);
                if (imageAddress < base) {
                    QMessageBox::warning(this, QStringLiteral("Адрес флага вне BIN"),
                        QStringLiteral("Адрес флага «%1» меньше базового адреса BIN.")
                            .arg(label));
                    return;
                }
                const quint64 offset = target.binarySegmentOffset + imageAddress - base;
                if (!updatedBytes.contains(offset)) {
                    qint64 byteValue = 0;
                    QString error;
                    if (!document_.readCell(offset, 1, openj7::StorageKind::UInt8,
                                            &byteValue, nullptr, &error)) {
                        QMessageBox::warning(this, QStringLiteral("Флаг не прочитан"), error);
                        return;
                    }
                    updatedBytes.insert(offset, static_cast<quint8>(byteValue));
                }
                quint8 byteValue = updatedBytes.value(offset);
                const quint8 mask = static_cast<quint8>(1u << bit);
                if (sourceFlags.value(label))
                    byteValue |= mask;
                else
                    byteValue &= static_cast<quint8>(~mask);
                updatedBytes.insert(offset, byteValue);
            }
        }
        if (updatedBytes.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("Флаги не импортированы"),
                QStringLiteral("В выбранной записи CTE нет флагов для записи."));
            return;
        }
        QVector<quint64> offsets;
        offsets.reserve(updatedBytes.size());
        for (auto it = updatedBytes.cbegin(); it != updatedBytes.cend(); ++it)
            offsets.append(it.key());
        const ByteSnapshot before = captureBytes(offsets);
        QString error;
        for (auto it = updatedBytes.cbegin(); it != updatedBytes.cend(); ++it) {
            if (!document_.writeCell(it.key(), 1, openj7::StorageKind::UInt8,
                                     it.value(), &error)) {
                for (const auto &oldByte : before)
                    document_.writeCell(oldByte.first, 1, openj7::StorageKind::UInt8,
                                        oldByte.second, nullptr);
                QMessageBox::warning(this, QStringLiteral("Флаги не импортированы"), error);
                return;
            }
        }
        recordByteChanges(before);
        showCalibration(tree_->currentItem());
        updateStatus();
        updateWindowTitle();
    }
    statusBar()->showMessage(QStringLiteral("Калибровка «%1» импортирована из CTE")
        .arg(target.name), 5000);
}
