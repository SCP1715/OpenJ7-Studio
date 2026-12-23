#include "binarydocument.h"

#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>

namespace openj7 {
namespace {

bool isLittleEndian(StorageKind storage)
{
    return storage != StorageKind::UInt16BigEndian
        && storage != StorageKind::Int16BigEndian;
}

bool isSigned(StorageKind storage)
{
    return storage == StorageKind::Int8
        || storage == StorageKind::Int16LittleEndian
        || storage == StorageKind::Int16BigEndian;
}

}

bool BinaryDocument::load(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }

    bytes_ = file.readAll();
    path_ = path;
    dirty_ = false;
    return true;
}

bool BinaryDocument::save(QString *error)
{
    if (!isOpen()) {
        if (error)
            *error = QStringLiteral("Сначала откройте BIN-файл.");
        return false;
    }
    return saveAs(path_, error);
}

bool BinaryDocument::saveAs(const QString &path, QString *error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.write(bytes_) != bytes_.size()) {
        if (error)
            *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }

    path_ = path;
    dirty_ = false;
    return true;
}

QString BinaryDocument::sha256() const
{
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes_, QCryptographicHash::Sha256).toHex().toUpper());
}

bool BinaryDocument::readCell(quint64 offset, int width, StorageKind storage,
                              qint64 *value, quint16 *raw, QString *error) const
{
    if (width != 1 && width != 2) {
        if (error)
            *error = QStringLiteral("Поддерживаются ячейки размером 1 или 2 байта.");
        return false;
    }
    const bool separated = storage == StorageKind::UInt16Separated;
    if (offset >= static_cast<quint64>(bytes_.size())
        || (!separated
            && static_cast<quint64>(width) > static_cast<quint64>(bytes_.size()) - offset)
        || (separated && offset + 0x100u >= static_cast<quint64>(bytes_.size()))) {
        if (error)
            *error = QStringLiteral("Ячейка выходит за границы BIN.");
        return false;
    }

    const auto first = static_cast<quint8>(bytes_.at(static_cast<int>(offset)));
    quint16 bits = first;
    if (separated) {
        const auto high = static_cast<quint8>(bytes_.at(static_cast<int>(offset + 0x100u)));
        bits = static_cast<quint16>(first | (static_cast<quint16>(high) << 8));
    } else if (width == 2) {
        const auto second = static_cast<quint8>(bytes_.at(static_cast<int>(offset + 1)));
        bits = isLittleEndian(storage)
            ? static_cast<quint16>(first | (static_cast<quint16>(second) << 8))
            : static_cast<quint16>((static_cast<quint16>(first) << 8) | second);
    }

    if (raw)
        *raw = bits;
    if (value) {
        if (isSigned(storage) && width == 1)
            *value = (bits & 0x80u) != 0 ? static_cast<qint64>(bits) - 0x100 : bits;
        else if (isSigned(storage) && width == 2)
            *value = (bits & 0x8000u) != 0 ? static_cast<qint64>(bits) - 0x10000 : bits;
        else
            *value = bits;
    }
    return true;
}

bool BinaryDocument::writeCell(quint64 offset, int width, StorageKind storage,
                               qint64 value, QString *error)
{
    if (width != 1 && width != 2) {
        if (error)
            *error = QStringLiteral("Поддерживаются ячейки размером 1 или 2 байта.");
        return false;
    }

    const bool signedValue = isSigned(storage);
    const qint64 minimum = signedValue ? (width == 1 ? -128 : -32768) : 0;
    const qint64 maximum = signedValue ? (width == 1 ? 127 : 32767)
                                       : (width == 1 ? 255 : 65535);
    if (value < minimum || value > maximum) {
        if (error)
            *error = QStringLiteral("Значение вне диапазона выбранного типа.");
        return false;
    }
    const bool separated = storage == StorageKind::UInt16Separated;
    if (offset >= static_cast<quint64>(bytes_.size())
        || (!separated
            && static_cast<quint64>(width) > static_cast<quint64>(bytes_.size()) - offset)
        || (separated && offset + 0x100u >= static_cast<quint64>(bytes_.size()))) {
        if (error)
            *error = QStringLiteral("Ячейка выходит за границы BIN.");
        return false;
    }

    const quint16 bits = static_cast<quint16>(value);
    quint16 currentBits = 0;
    if (!readCell(offset, width, storage, nullptr, &currentBits, error))
        return false;
    if (currentBits == bits)
        return true;

    const bool little = isLittleEndian(storage);
    if (separated) {
        bytes_[static_cast<int>(offset)] = static_cast<char>(bits & 0xFF);
        bytes_[static_cast<int>(offset + 0x100u)] = static_cast<char>(bits >> 8);
    } else {
        bytes_[static_cast<int>(offset)] = static_cast<char>(
            width == 1 ? bits & 0xFF : (little ? bits & 0xFF : bits >> 8));
    }
    if (width == 2 && !separated) {
        bytes_[static_cast<int>(offset + 1)] = static_cast<char>(
            little ? bits >> 8 : bits & 0xFF);
    }
    dirty_ = true;
    return true;
}

}
