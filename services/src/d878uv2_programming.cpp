// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "dmm/services/d878uv2_programming.h"

#include "dmm/services/log.h"

#include <string_view>

namespace dmm::services {

namespace {

constexpr std::string_view Enter = "PROGRAM";
constexpr std::string_view Leave = "END";
constexpr std::uint8_t Identify = 0x02;
constexpr std::uint8_t Ack = 0x06;
constexpr std::uint8_t Refused = 0x15;
// 'I', model, band code, version, 06. The band code says what the radio
// transmits on: 144-146 and 430-440 MHz. Codeplug tools accept only the
// versions they know.
constexpr std::uint8_t Identity[16] = {'I', 'D', '8', '7', '8', 'U', 'V', '2', 0x03, 'V', '1', '0', '1', 0, 0, Ack};
constexpr std::size_t ReadBytes = 6;
constexpr std::size_t WriteBytes = 24;

std::uint32_t bigEndian(const std::uint8_t *p)
{
    return static_cast<std::uint32_t>(p[0]) << 24 | static_cast<std::uint32_t>(p[1]) << 16 |
        static_cast<std::uint32_t>(p[2]) << 8 | p[3];
}

// Apart, so that a line's buffer takes no stack while the flash is written.
[[gnu::noinline]] void report(log::Level level, std::string_view text)
{
    log::Line(level, "programming") << "contact list " << text;
}

} // namespace

bool D878Uv2Programming::active(os::Ticks now)
{
    if (m_program && now - m_lastAt >= IdleMs) {
        // The PC went away: what was not completed is dropped.
        if (m_writer.waiting() != 0) {
            report(log::Level::Warning, "kept as it was: the PC went away");
        }
        m_changed = m_changed || m_writer.wrote();
        m_writer.abandon();
        leave();
    }
    return m_program;
}

bool D878Uv2Programming::beginLocalWrite()
{
    m_localWrite.store(true);
    if (m_program.load()) {
        m_localWrite.store(false);
        return false;
    }
    return true;
}

void D878Uv2Programming::leave()
{
    m_program = false;
    m_have = 0;
}

void D878Uv2Programming::startSession(os::Ticks now, Writer write)
{
    // Each session starts with a clean writer: a failure in an earlier one
    // does not refuse this one's writes.
    m_writer.abandon();
    m_missing.reset();
    m_incomplete = false;
    m_have = 0;
    m_startedAt = now;
    m_fresh = true;
    constexpr std::uint8_t Answer[] = {'Q', 'X', Ack};
    write(Answer);
}

void D878Uv2Programming::endSession(Writer write)
{
    m_changed = m_changed || m_writer.wrote();
    const bool finished = m_writer.finish();
    const bool list = m_writer.waiting() != 0;
    const bool whole = !list || (finished && !m_incomplete && !m_missing && m_writer.wholeDirectory());
    const bool ok = finished && whole;
    // Answered before the blocks take over: with a large list that can take
    // longer than the PC waits.
    write(std::span(ok ? &Ack : &Refused, 1));
    if (list) {
        if (!ok) {
            report(log::Level::Warning, finished ? "kept as it was: not all of it came" : "kept as it was: a write failed");
        } else if (m_writer.commit()) {
            report(log::Level::Info, "updated");
        } else {
            report(log::Level::Warning, "updated in part, write it again");
        }
        m_changed = m_changed || ok;
    }
    // A failed session leaves the writer clean for the radio's own settings
    // save.
    m_writer.abandon();
    leave();
}

void D878Uv2Programming::feed(std::span<const std::uint8_t> bytes, os::Ticks now, Writer write)
{
    if (m_have != 0 && now - m_lastAt >= CommandTimeoutMs) {
        dropHalfCommand();
    }
    for (const std::uint8_t b : bytes) {
        if (!active(now)) {
            m_matched = b == static_cast<std::uint8_t>(Enter[m_matched]) ? m_matched + 1 : b == 'P' ? 1
                                                                                                    : 0;
            if (m_matched == Enter.size()) {
                m_matched = 0;
                // Program mode is claimed first, then a write of the radio's
                // own is let finish; beginLocalWrite() checks in the other
                // order, so the two never write at once.
                m_program.store(true);
                os::Ticks waited = 0;
                for (; m_localWrite.load() && waited < LocalWriteWaitMs; waited += 5) {
                    os::sleepMs(5);
                }
                if (m_localWrite.load()) {
                    // Still writing: no answer, and the PC asks again.
                    m_program.store(false);
                    continue;
                }
                m_lastAt = now;
                startSession(now + waited, write);
            }
            continue;
        }
        m_lastAt = now;
        m_command[m_have++] = b;
        command(write);
    }
}

// A write of which only a part came is missing, like one that was refused.
void D878Uv2Programming::dropHalfCommand()
{
    if (m_program && m_command[0] == 'W') {
        if (m_have < 5) {
            m_incomplete = true;
        } else if (const std::uint32_t address = bigEndian(&m_command[1]); D878Uv2CodeplugWriter::replaces(address)) {
            m_incomplete = m_incomplete || (m_missing && *m_missing != address);
            m_missing = address;
        }
    }
    m_have = 0;
}

// Takes a complete write command: 'W', address, length 16, data, sum, 06.
bool D878Uv2Programming::takeWrite()
{
    std::uint8_t sum = 0;
    for (std::size_t i = 1; i < 22; ++i) {
        sum = static_cast<std::uint8_t>(sum + m_command[i]);
    }
    const std::uint32_t address = bigEndian(&m_command[1]);
    const bool sound = m_command[5] == 16 && m_command[22] == sum && m_command[23] == Ack;
    const bool ok = sound && m_writer.write(address, std::span<const std::uint8_t>(&m_command[6], 16));
    m_incomplete = m_incomplete || (m_missing && *m_missing != address);
    m_missing.reset();
    // A garbled one may have been for any address.
    if (!ok && (!sound || D878Uv2CodeplugWriter::replaces(address))) {
        m_missing = address;
    }
    return ok;
}

// Acts on the command collected so far, once it is complete.
void D878Uv2Programming::command(Writer write)
{
    const std::uint8_t first = m_command[0];
    m_fresh = m_fresh && first == static_cast<std::uint8_t>(Enter[0]);
    if (first == Identify) {
        m_have = 0;
        write(Identity);
    } else if (first == 'R') {
        if (m_have < ReadBytes) {
            return;
        }
        m_have = 0;
        const std::size_t length = m_command[5];
        if (length == 0 || length > MaxRead) {
            return;
        }
        std::uint8_t answer[6 + MaxRead + 2];
        answer[0] = 'W';
        for (std::size_t i = 1; i < 6; ++i) {
            answer[i] = m_command[i];
        }
        if (!readable(m_codeplug.read(bigEndian(&m_command[1]), std::span(&answer[6], length)))) {
            return;
        }
        std::uint8_t sum = 0;
        for (std::size_t i = 1; i < 6 + length; ++i) {
            sum = static_cast<std::uint8_t>(sum + answer[i]);
        }
        answer[6 + length] = sum;
        answer[7 + length] = Ack;
        write(std::span(answer, 8 + length));
    } else if (first == 'W') {
        if (m_have < WriteBytes) {
            return;
        }
        m_have = 0;
        write(std::span(takeWrite() ? &Ack : &Refused, 1));
    } else if (first == static_cast<std::uint8_t>(Enter[0])) {
        // A PC that starts over, as after a lost connection.
        if (m_command[m_have - 1] != static_cast<std::uint8_t>(Enter[m_have - 1])) {
            m_have = 0;
        } else if (m_have == Enter.size()) {
            m_have = 0;
            // Signed: a session that waited to start did so after its command
            // came.
            if (m_fresh && static_cast<std::int32_t>(m_lastAt - m_startedAt) < static_cast<std::int32_t>(RepeatMs)) {
                return;
            }
            if (m_writer.waiting() != 0) {
                report(log::Level::Warning, "kept as it was: the PC started over");
            }
            if (m_writer.wrote()) {
                m_changed = true;
                m_writer.abandon();
                leave();
                return;
            }
            startSession(m_lastAt, write);
        }
    } else if (first == static_cast<std::uint8_t>(Leave[0])) {
        if (m_command[m_have - 1] != static_cast<std::uint8_t>(Leave[m_have - 1])) {
            m_have = 0;
        } else if (m_have == Leave.size()) {
            endSession(write);
        }
    } else {
        // Not a command: skipped.
        m_have = 0;
    }
}

} // namespace dmm::services
