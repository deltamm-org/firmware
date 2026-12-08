// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "sct3258_boot_slot.h"

#include "zlib_crc.h"

#include "dmm/drivers/baseband/sct3258_boot_slot.h"

#include <QCryptographicHash>
#include <QStringList>
#include <QtEndian>

#include <cstddef>

using dmm::drivers::baseband::Sct3258BootSlot;

namespace {

// The same table as cmake/BasebandBootBlob.cmake.
constexpr KnownFactoryFile Known[] = {
    {"D878UVII V3.06", "0973126fc33fda1d734dbc064852648710de52f44c2bc7df07bc9fd4272cfef8", 0xDBAD2},
    {"D878UVII V3.08N", "97d1d8428f3865f7db2612ee144a65a9d42db562c563363e5d69423d1e37b536", 0xDBB42},
    {"D878UVII V4.00", "8f840cfcfc1bb9acab65429ced211481eeb80079725ec46cf225afce071afeeb", 0xD9CC6},
};

constexpr qsizetype SlotSize = sizeof(Sct3258BootSlot);
constexpr qsizetype Capacity = Sct3258BootSlot::Capacity;

QByteArrayView magic()
{
    return {dmm::drivers::baseband::Sct3258BootSlotMagic, Sct3258BootSlot::MagicSize};
}

quint32 field(const QByteArray &image, qsizetype offset)
{
    return qFromLittleEndian<quint32>(image.constData() + offset);
}

QByteArray sha256Hex(QByteArrayView data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

} // namespace

const std::span<const KnownFactoryFile> KnownFactoryFiles = Known;
const char *const BootProgramSha256 = "743515b9f7cd90737c1fff29b652b7558bc5a56487ec38df4fdea8877e7a619a";

BootSlotScan scanBootSlot(const QByteArray &image)
{
    BootSlotScan scan;
    const qsizetype at = image.indexOf(magic());
    if (at < 0) {
        return scan;
    }
    scan.offset = at;
    scan.state = BootSlotScan::State::Invalid;
    if (image.indexOf(magic(), at + 1) >= 0) {
        scan.problem = QStringLiteral("the image has more than one boot slot marker");
        return scan;
    }
    if (image.size() - at < SlotSize) {
        scan.problem = QStringLiteral("the boot slot is cut off at the end of the image");
        return scan;
    }
    const quint32 version = field(image, at + offsetof(Sct3258BootSlot, version));
    const quint32 capacity = field(image, at + offsetof(Sct3258BootSlot, capacity));
    const quint32 length = field(image, at + offsetof(Sct3258BootSlot, length));
    const quint32 crc = field(image, at + offsetof(Sct3258BootSlot, crc));
    const QByteArray data = image.mid(at + offsetof(Sct3258BootSlot, data), Capacity);
    if (version != Sct3258BootSlot::FormatVersion) {
        scan.problem = QStringLiteral("the boot slot has format version %1, not %2").arg(version).arg(Sct3258BootSlot::FormatVersion);
    } else if (capacity != Sct3258BootSlot::Capacity) {
        scan.problem = QStringLiteral("the boot slot holds %1 bytes, not %2").arg(capacity).arg(Sct3258BootSlot::Capacity);
    } else if (length == 0 && crc == 0 && data.count('\0') == Capacity) {
        scan.state = BootSlotScan::State::Empty;
    } else if (length == Sct3258BootSlot::Capacity && crc == dmmCrc32(data)) {
        scan.state = BootSlotScan::State::Filled;
    } else {
        scan.problem = QStringLiteral("the boot slot is neither empty nor filled with a matching CRC");
    }
    return scan;
}

QString fillBootSlot(QByteArray &image, const QByteArray &program)
{
    if (program.size() != Capacity) {
        return QStringLiteral("the boot program has %1 bytes, not %2").arg(program.size()).arg(Capacity);
    }
    const BootSlotScan scan = scanBootSlot(image);
    switch (scan.state) {
    case BootSlotScan::State::Missing:
        return QStringLiteral("the image has no boot slot");
    case BootSlotScan::State::Invalid:
        return scan.problem;
    case BootSlotScan::State::Filled:
        return QStringLiteral("the image's boot slot is already filled");
    case BootSlotScan::State::Empty:
        break;
    }
    QByteArray header(8, '\0');
    qToLittleEndian<quint32>(Sct3258BootSlot::Capacity, header.data());
    qToLittleEndian<quint32>(dmmCrc32(program), header.data() + 4);
    image.replace(scan.offset + offsetof(Sct3258BootSlot, length), header.size(), header);
    image.replace(scan.offset + offsetof(Sct3258BootSlot, data), Capacity, program);
    return {};
}

QString cutBootProgram(const QByteArray &factory, std::span<const KnownFactoryFile> known, const char *programSha256,
    QByteArray &program, QString *name)
{
    const QByteArray hash = sha256Hex(factory);
    for (const KnownFactoryFile &file : known) {
        if (hash != file.sha256) {
            continue;
        }
        if (factory.size() - file.bootOffset < Capacity) {
            return QStringLiteral("the factory file is too short for its boot program");
        }
        const QByteArray cut = factory.mid(file.bootOffset, Capacity);
        if (sha256Hex(cut) != programSha256) {
            return QStringLiteral("the boot program in the factory file does not match");
        }
        program = cut;
        if (name != nullptr) {
            *name = QString::fromLatin1(file.name);
        }
        return {};
    }
    QStringList names;
    for (const KnownFactoryFile &file : known) {
        names << QString::fromLatin1(file.name);
    }
    return QStringLiteral("not a factory firmware file dmm-radio knows (supported: %1)").arg(names.join(QStringLiteral(", ")));
}

QString cutBootProgram(const QByteArray &factory, QByteArray &program, QString *name)
{
    return cutBootProgram(factory, KnownFactoryFiles, BootProgramSha256, program, name);
}
