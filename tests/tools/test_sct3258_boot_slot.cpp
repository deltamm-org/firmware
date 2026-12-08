// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "sct3258_boot_slot.h"
#include "zlib_crc.h"

#include <QCryptographicHash>
#include <QtEndian>
#include <doctest/doctest.h>

namespace {

constexpr qsizetype SlotAt = 1000;

QByteArray le32(quint32 v)
{
    QByteArray b(4, '\0');
    qToLittleEndian(v, b.data());
    return b;
}

QByteArray emptySlot()
{
    return QByteArray("DMM-SCT3258-BOOT") + le32(1) + le32(2048) + le32(0) + le32(0) + QByteArray(2048, '\0');
}

// Synthetic image: filler bytes around a slot at SlotAt.
QByteArray imageWith(const QByteArray &slot)
{
    QByteArray image(SlotAt, '\x5A');
    image += slot;
    image += QByteArray(300, '\xA5');
    return image;
}

QByteArray program()
{
    QByteArray p(2048, '\0');
    for (int i = 0; i < p.size(); ++i) {
        p[i] = static_cast<char>(i * 13 + 1);
    }
    return p;
}

QByteArray filledSlot(const QByteArray &prog)
{
    return QByteArray("DMM-SCT3258-BOOT") + le32(1) + le32(2048) + le32(2048) + le32(dmmCrc32(prog)) + prog;
}

QByteArray sha256Hex(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

} // namespace

TEST_CASE("the boot slot scan tells missing, empty, filled and broken slots apart")
{
    CHECK(scanBootSlot(QByteArray(4000, '\0')).state == BootSlotScan::State::Missing);

    BootSlotScan scan = scanBootSlot(imageWith(emptySlot()));
    CHECK(scan.state == BootSlotScan::State::Empty);
    CHECK(scan.offset == SlotAt);

    CHECK(scanBootSlot(imageWith(filledSlot(program()))).state == BootSlotScan::State::Filled);

    CHECK(scanBootSlot(imageWith(emptySlot()) + emptySlot()).state == BootSlotScan::State::Invalid);
    CHECK(scanBootSlot(imageWith(emptySlot()).left(SlotAt + 2079)).state == BootSlotScan::State::Invalid);

    QByteArray slot = emptySlot();
    slot.replace(16, 4, le32(2));
    CHECK(scanBootSlot(imageWith(slot)).state == BootSlotScan::State::Invalid);
    slot = emptySlot();
    slot.replace(20, 4, le32(4096));
    CHECK(scanBootSlot(imageWith(slot)).state == BootSlotScan::State::Invalid);
    slot = emptySlot();
    slot[500] = 1;
    CHECK(scanBootSlot(imageWith(slot)).state == BootSlotScan::State::Invalid);
    slot = filledSlot(program());
    slot[500] = static_cast<char>(slot[500] ^ 1);
    CHECK(scanBootSlot(imageWith(slot)).state == BootSlotScan::State::Invalid);
}

TEST_CASE("filling an empty slot gives the image a slot filled in place")
{
    QByteArray image = imageWith(emptySlot());
    CHECK(fillBootSlot(image, program()).isEmpty());
    CHECK(image == imageWith(filledSlot(program())));
}

TEST_CASE("filling refuses images it cannot fill and leaves them as they were")
{
    const QByteArray prog = program();
    for (QByteArray image : {QByteArray(4000, '\0'), imageWith(emptySlot()) + emptySlot(), imageWith(filledSlot(prog))}) {
        const QByteArray before = image;
        CHECK_FALSE(fillBootSlot(image, prog).isEmpty());
        CHECK(image == before);
    }
    QByteArray image = imageWith(emptySlot());
    CHECK_FALSE(fillBootSlot(image, prog.left(2047)).isEmpty());
    CHECK(image == imageWith(emptySlot()));
}

TEST_CASE("the boot program is cut from a known factory file and checked")
{
    QByteArray factory(10000, '\x33');
    factory.replace(5000, 2048, program());
    const QByteArray factoryHash = sha256Hex(factory);
    const QByteArray programHash = sha256Hex(program());
    const KnownFactoryFile known[] = {{"Other", "00", 10}, {"Test file", factoryHash.constData(), 5000}};

    QByteArray cut;
    QString name;
    CHECK(cutBootProgram(factory, known, programHash.constData(), cut, &name).isEmpty());
    CHECK(cut == program());
    CHECK(name == QStringLiteral("Test file"));

    cut.clear();
    QByteArray changed = factory;
    changed[0] = 0;
    CHECK_FALSE(cutBootProgram(changed, known, programHash.constData(), cut).isEmpty());
    CHECK(cut.isEmpty());

    const QByteArray wrongProgram = sha256Hex(QByteArray(2048, '\0'));
    CHECK_FALSE(cutBootProgram(factory, known, wrongProgram.constData(), cut).isEmpty());
    CHECK(cut.isEmpty());

    const KnownFactoryFile pastEnd[] = {{"Short", factoryHash.constData(), 9000}};
    CHECK_FALSE(cutBootProgram(factory, pastEnd, programHash.constData(), cut).isEmpty());
    CHECK(cut.isEmpty());
}
