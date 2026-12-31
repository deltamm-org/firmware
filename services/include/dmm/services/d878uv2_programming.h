// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#pragma once

#include "dmm/lib/fn_ref.h"
#include "dmm/os/os.h"
#include "dmm/services/d878uv2_codeplug.h"
#include "dmm/services/programming.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace dmm::services {

/// The D878UVII's PC programming protocol, as codeplug tools speak it on
/// the radio's serial port:
///   "PROGRAM"                       enters program mode; answer "QX" 06
///   02                              identify; answer 'I', the model (7
///                                   bytes), the band code, the version
///                                   (6 bytes), 06
///   'R' address:u32 length:u8       read; answer 'W', the address, the
///                                   length, the data, a sum, 06
///   'W' address:u32 length:u8 data sum 06
///                                   write; answer 06
///   "END"                           leaves program mode; answer 06
/// Addresses are big-endian codeplug addresses. The sum is the low byte of
/// the address, length and data bytes added up. A write the codeplug
/// writer refuses is answered 15. "END" completes the writing: it is
/// answered once everything is on the flash, then the contact ID table and
/// user directory take over. They are dropped, and "END" is answered 15,
/// - if the user directory is not whole, or
/// - if a write for them was refused, or any came garbled or in part, and
///   was not sent again.
/// Program mode ending without "END" drops what was not completed, as does
/// a "PROGRAM" in it; that one starts a new session, or, once codeplug
/// blocks were written, ends program mode unanswered, as the radio must
/// start again first.
class D878Uv2Programming
{
public:
    using Writer = lib::FnRef<void(std::span<const std::uint8_t>)>;

    static constexpr std::size_t MaxRead = 64;
    /// Program mode ends after this long without a command, as when the
    /// program on the PC went away without "END".
    static constexpr os::Ticks IdleMs = 10'000;
    /// A command not completed in this time is dropped.
    static constexpr os::Ticks CommandTimeoutMs = 1000;

    D878Uv2Programming(D878Uv2Codeplug &codeplug, D878Uv2CodeplugWriter &writer)
        : m_codeplug(codeplug), m_writer(writer)
    {
    }

    /// Takes received bytes; replies go to @p write. In program mode all
    /// bytes are this protocol's; outside it, only "PROGRAM" is.
    void feed(std::span<const std::uint8_t> bytes, os::Ticks now, Writer write);

    /// In program mode, where the port carries only this protocol.
    bool active(os::Ticks now);

    /// What the PC is writing. A codeplug may bring its contact ID table
    /// too: it stays a codeplug.
    PcWrite writing() const
    {
        return !m_program.load()   ? PcWrite::None
            : m_writer.merging()   ? PcWrite::Codeplug
            : m_writer.replacing() ? PcWrite::Contacts
                                   : PcWrite::None;
    }

    /// For a write of the radio's own through the same codeplug writer,
    /// from another task: false while the PC is in program mode. Until
    /// endLocalWrite(), "PROGRAM" waits for it, up to LocalWriteWaitMs, and
    /// goes unanswered if it is still writing then.
    bool beginLocalWrite();
    void endLocalWrite() { m_localWrite.store(false); }
    static constexpr os::Ticks LocalWriteWaitMs = 1500;
    /// A second "PROGRAM" this soon after the first was sent before its
    /// answer, and gets none of its own.
    static constexpr os::Ticks RepeatMs = 500;

    /// True once after a program mode in which the codeplug was written:
    /// the radio should start again with it.
    bool takeCodeplugChanged()
    {
        const bool changed = m_changed;
        m_changed = false;
        return changed;
    }

private:
    void command(Writer write);
    void startSession(os::Ticks now, Writer write);
    void endSession(Writer write);
    bool takeWrite();
    void dropHalfCommand();
    void leave();

    D878Uv2Codeplug &m_codeplug;
    D878Uv2CodeplugWriter &m_writer;
    std::atomic<bool> m_program{false};
    std::atomic<bool> m_localWrite{false};
    bool m_changed = false;
    // The address of a write that is missing, until the next write; true
    // once that was not the same one again.
    std::optional<std::uint32_t> m_missing;
    bool m_incomplete = false;
    // When the session started, and that nothing but that came since.
    os::Ticks m_startedAt = 0;
    bool m_fresh = false;
    std::size_t m_matched = 0; // of "PROGRAM", outside program mode
    std::uint8_t m_command[24]{};
    std::size_t m_have = 0;
    os::Ticks m_lastAt = 0;
};

} // namespace dmm::services
