// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#pragma once

#include <QByteArray>
#include <QString>

#include <span>

/// The SCT3258 boot slot in a firmware image
/// (dmm/drivers/baseband/sct3258_boot_slot.h).
struct BootSlotScan
{
    enum class State
    {
        Missing,
        Empty,
        Filled,
        Invalid
    };

    State state = State::Missing;
    /// Where the slot starts in the image, or -1 if it has none.
    qsizetype offset = -1;
    /// Why the slot cannot be used, when Invalid.
    QString problem;
};

/// Finds and checks the boot slot in @p image. A slot is Invalid when its
/// marker occurs more than once, it is cut off, its version or capacity
/// differ from this tool's, or it is neither all empty nor filled with a
/// matching CRC.
BootSlotScan scanBootSlot(const QByteArray &image);

/// Fills the empty boot slot in @p image with @p program (2048 bytes).
/// Returns an empty string, or why it refused and left @p image as it was.
QString fillBootSlot(QByteArray &image, const QByteArray &program);

/// A factory firmware file that holds the boot program.
struct KnownFactoryFile
{
    const char *name;
    /// SHA-256 of the whole file, lowercase hex.
    const char *sha256;
    qsizetype bootOffset;
};

/// The factory files dmm-radio knows, and the boot program's SHA-256.
extern const std::span<const KnownFactoryFile> KnownFactoryFiles;
extern const char *const BootProgramSha256;

/// Cuts the boot program out of the factory .CDD file @p factory, found
/// by its SHA-256 in @p known and checked against @p programSha256
/// (lowercase hex). Sets @p name to the file's name when given. Returns an
/// empty string, or why it failed.
QString cutBootProgram(const QByteArray &factory, std::span<const KnownFactoryFile> known, const char *programSha256,
    QByteArray &program, QString *name = nullptr);

/// The same with KnownFactoryFiles and BootProgramSha256.
QString cutBootProgram(const QByteArray &factory, QByteArray &program, QString *name = nullptr);
