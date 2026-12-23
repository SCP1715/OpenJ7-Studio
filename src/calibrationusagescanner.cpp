#include "calibrationusagescanner.h"

#include <QQueue>

namespace openj7 {
namespace {

constexpr quint16 kVectorSlots[] = {
    0x0000, 0x0003, 0x000B, 0x0013, 0x001B, 0x0023, 0x002B, 0x0043,
    0x004B, 0x0053, 0x005B, 0x0063, 0x006B, 0x0083, 0x0093, 0x009B,
    0x00A3, 0x00AB, 0x00D3, 0x00DB
};

bool isAjmp(quint8 opcode)
{
    return (opcode & 0x1Fu) == 0x01u;
}

bool isAcall(quint8 opcode)
{
    return (opcode & 0x1Fu) == 0x11u;
}

int instructionLength(quint8 opcode)
{
    if (isAjmp(opcode) || isAcall(opcode))
        return 2;

    switch (opcode) {
    case 0x02: case 0x10: case 0x12: case 0x20: case 0x30:
    case 0x43: case 0x53: case 0x63: case 0x75: case 0x85: case 0x90: case 0xD5:
        return 3;
    default:
        break;
    }
    if (opcode >= 0xB4 && opcode <= 0xBF)
        return 3;

    if ((opcode >= 0x76 && opcode <= 0x7F)
        || (opcode >= 0x86 && opcode <= 0x8F)
        || (opcode >= 0xA6 && opcode <= 0xAF)
        || (opcode >= 0xD8 && opcode <= 0xDF))
        return 2;
    if (opcode >= 0x05 && opcode <= 0x95 && (opcode & 0x0Fu) == 0x05u
        && opcode != 0x75 && opcode != 0x85)
        return 2;

    switch (opcode) {
    case 0x24: case 0x34: case 0x40: case 0x42: case 0x44: case 0x50:
    case 0x52: case 0x54: case 0x60: case 0x62: case 0x64: case 0x70:
    case 0x72: case 0x74: case 0x80: case 0x82:
    case 0x92: case 0x94: case 0xA0: case 0xA2: case 0xB0: case 0xB2:
    case 0xC0: case 0xC2: case 0xD0: case 0xD2: case 0xE5: case 0xF5:
        return 2;
    default:
        return 1;
    }
}

quint16 relativeTarget(quint16 pc, int instructionSize, quint8 relative)
{
    const int displacement = relative < 0x80u
        ? static_cast<int>(relative) : static_cast<int>(relative) - 0x100;
    return static_cast<quint16>(pc + instructionSize + displacement);
}

bool isConditionalBranch(quint8 opcode)
{
    return opcode == 0x10 || opcode == 0x20 || opcode == 0x30
        || opcode == 0x40 || opcode == 0x50 || opcode == 0x60 || opcode == 0x70
        || (opcode >= 0xB4 && opcode <= 0xBF) || opcode == 0xD5
        || (opcode >= 0xD8 && opcode <= 0xDF);
}

bool hasOpenJ7Signature(const QByteArray &image)
{
    constexpr int requiredSize = 0xBEFE + 1;
    if (image.size() < requiredSize)
        return false;
    return image.mid(0x6002, 12) == QByteArray("I666X13J7.2\0", 12)
        || image.mid(0x8042, 8) == QByteArray("I666X13\0", 8)
        || image.mid(0xBE52, 12) == QByteArray::fromHex("80F110615A800092F1105A91");
}

void enqueue(QQueue<quint16> *pending, quint32 address, int imageSize)
{
    if (address < static_cast<quint32>(imageSize) && address <= 0xFFFFu)
        pending->enqueue(static_cast<quint16>(address));
}

}

CalibrationUsageScanResult CalibrationUsageScanner::scan(const QByteArray &image)
{
    CalibrationUsageScanResult result;
    result.isOpenJ7Image = hasOpenJ7Signature(image);
    if (!result.isOpenJ7Image)
        return result;

    QQueue<quint16> pending;
    // Достижимость от reset и векторов исключает совпадения в таблицах данных.
    for (const quint16 vector : kVectorSlots)
        pending.enqueue(vector);
    QSet<quint16> decoded;

    while (!pending.isEmpty()) {
        quint16 pc = pending.dequeue();
        while (pc < image.size() && !decoded.contains(pc)) {
            const quint8 opcode = static_cast<quint8>(image.at(pc));
            const int size = instructionLength(opcode);
            if (static_cast<int>(pc) + size > image.size())
                break;
            decoded.insert(pc);

            if (opcode == 0x90) {
                const quint16 address = static_cast<quint16>(
                    (static_cast<quint8>(image.at(pc + 1)) << 8)
                    | static_cast<quint8>(image.at(pc + 2)));
                const int next = static_cast<int>(pc) + 3;
                const bool xdataAccess = next < image.size()
                    && (static_cast<quint8>(image.at(next)) == 0xE0u
                        || static_cast<quint8>(image.at(next)) == 0xF0u);
                if (!xdataAccess)
                    result.referencedAddresses.insert(address);
            }

            const quint16 nextPc = static_cast<quint16>(pc + size);
            if (isAjmp(opcode) || isAcall(opcode)) {
                const quint16 target = static_cast<quint16>(
                    ((static_cast<quint32>(pc + 2) & 0xF800u)
                     | (static_cast<quint32>(opcode & 0xE0u) << 3)
                     | static_cast<quint8>(image.at(pc + 1))) & 0xFFFFu);
                enqueue(&pending, target, image.size());
                if (isAcall(opcode))
                    enqueue(&pending, nextPc, image.size());
                break;
            }

            if (opcode == 0x02 || opcode == 0x12) {
                const quint16 target = static_cast<quint16>(
                    (static_cast<quint8>(image.at(pc + 1)) << 8)
                    | static_cast<quint8>(image.at(pc + 2)));
                enqueue(&pending, target, image.size());
                if (opcode == 0x12)
                    enqueue(&pending, nextPc, image.size());
                break;
            }

            if (isConditionalBranch(opcode)) {
                const quint8 relative = (opcode == 0xD8 || opcode == 0xD9
                    || opcode == 0xDA || opcode == 0xDB || opcode == 0xDC
                    || opcode == 0xDD || opcode == 0xDE || opcode == 0xDF)
                    ? static_cast<quint8>(image.at(pc + 1))
                    : static_cast<quint8>(image.at(pc + size - 1));
                enqueue(&pending, relativeTarget(pc, size, relative), image.size());
                enqueue(&pending, nextPc, image.size());
                break;
            }

            if (opcode == 0x80) {
                enqueue(&pending, relativeTarget(pc, size,
                    static_cast<quint8>(image.at(pc + 1))), image.size());
                break;
            }
            if (opcode == 0x22 || opcode == 0x32 || opcode == 0x73)
                break;

            pc = nextPc;
        }
    }
    return result;
}

}
