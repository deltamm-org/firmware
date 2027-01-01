// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/hal/host_port_bus.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

// The chip side of the host port: after reset it takes 2048 raw bytes, then
// answers packets. Its status line reads "data waiting" from reset until
// the boot load, as the real chip's does, and while replies are queued.
class FakeSct3258 final : public dmm::hal::HostPortBus
{
public:
    bool answerBoot = true;
    std::uint8_t bootAck = 0x01;
    std::vector<std::vector<std::uint8_t>> packets; // fields of each packet received, type first
    /// Bytes still queued for the host when the last packet was received.
    std::size_t queuedAtLastPacket = 0;
    std::size_t bootBytes = 0;
    bool oddWriteSeen = false;
    /// A chip that has stopped working: no replies at all.
    bool silent = false;
    /// When set, each reply echoes this field instead of the one sent.
    std::uint8_t echoInstead = 0;
    /// Packets (type, fields) the chip sends after the next request, before
    /// its reply.
    std::vector<std::pair<std::uint8_t, std::vector<std::uint8_t>>> reportsBeforeReply;
    /// The reply to a control packet setting this field comes only after
    /// lateUs of waiting, counted by wait(). One reply is held at a time.
    std::uint8_t lateField = 0;
    unsigned lateUs = 0;
    /// Only the next such reply is late: lateField is cleared once it is
    /// held, so a request after it is answered at once.
    bool lateOnce = false;
    /// The next control reply comes marked as a far-end report, as the
    /// chip marks it after an event the command brought; used once.
    bool farEndAnswer = false;
    /// A chip that answers a rest only once woken: the rest's answer comes
    /// with the wake's, before it, and the wake's own after wakeLateUs.
    bool restAnswersOnWake = false;
    unsigned wakeLateUs = 0;
    /// The next so many wakes of a resting chip go unheard, as on its way
    /// to idle.
    int wakesMissed = 0;
    /// While a late reply is held, the replies after it wait behind it, as
    /// a chip answering in order does.
    bool inOrder = false;

    /// Time passing on the host's side; a late reply goes out once it is due.
    void wait(unsigned us)
    {
        if (m_late.empty()) {
            return;
        }
        m_lateLeftUs = us < m_lateLeftUs ? m_lateLeftUs - us : 0;
        if (m_lateLeftUs == 0) {
            m_out.insert(m_out.end(), m_late.begin(), m_late.end());
            m_late.clear();
        }
    }

    void write(const std::uint8_t *bytes, std::size_t count) override
    {
        if (count % 2 != 0) {
            oddWriteSeen = true;
        }
        for (std::size_t i = 0; i < count; ++i) {
            take(bytes[i]);
        }
    }

    std::uint8_t read() override
    {
        if (m_out.empty()) {
            return 0x5A; // what the bus reads when nothing is queued
        }
        const std::uint8_t b = m_out.front();
        m_out.pop_front();
        return b;
    }

    bool dataWaiting() override { return bootBytes < 2048 || !m_out.empty(); }

    void queue(std::uint8_t type, std::vector<std::uint8_t> fields)
    {
        std::vector<std::uint8_t> p = {0x84, 0xA9, 0x61, static_cast<std::uint8_t>(fields.size() >> 8),
            static_cast<std::uint8_t>(fields.size()), type};
        p.insert(p.end(), fields.begin(), fields.end());
        if (p.size() % 2 != 0) {
            p.push_back(0);
        }
        m_out.insert(m_out.end(), p.begin(), p.end());
    }

private:
    void take(std::uint8_t b)
    {
        if (bootBytes < 2048) {
            if (++bootBytes == 2048 && answerBoot) {
                queue(0x20, {0x17, bootAck});
            }
            return;
        }
        m_in.push_back(b);
        if (m_in.size() >= 6 && m_in[0] == 0x84 && m_in[1] == 0xA9 && m_in[2] == 0x61) {
            const std::size_t length = static_cast<std::size_t>(m_in[3] << 8 | m_in[4]);
            std::size_t total = 6 + length;
            total += total % 2;
            if (m_in.size() == total) {
                std::vector<std::uint8_t> fields(m_in.begin() + 5, m_in.begin() + 6 + static_cast<std::ptrdiff_t>(length));
                packets.push_back(fields);
                queuedAtLastPacket = m_out.size();
                const bool behind = inOrder && !m_late.empty();
                answer(fields);
                order(fields, queuedAtLastPacket, behind);
                m_in.clear();
            }
        } else if (m_in.size() >= 3 && !(m_in[0] == 0x84 && m_in[1] == 0xA9 && m_in[2] == 0x61)) {
            m_in.erase(m_in.begin());
        }
    }

    void answer(const std::vector<std::uint8_t> &p)
    {
        for (const auto &[t, f] : reportsBeforeReply) {
            queue(t, f);
        }
        reportsBeforeReply.clear();
        if (silent) {
            return;
        }
        const std::uint8_t type = p[0];
        const std::uint8_t field = p.size() > 1 ? p[1] : 0;
        if (wakesMissed > 0 && type == 0x00 && field == 0x15 && p.size() > 2 && p[2] == 0x00) {
            --wakesMissed;
            return;
        }
        if (echoInstead != 0) {
            queue(0x00, {echoInstead, 0x00});
            return;
        }
        if (type == 0x40) {
            queue(0x40, {0x17, 0x00});
        } else if (field >= 0x30 && field <= 0x32 && type != 0x20) {
            queue(0x00, {0x17, 0x01}); // a query without the read bit, as the real chip answers it
        } else if (field >= 0x30 && field <= 0x32) {
            const std::string text = field == 0x30 ? "CT3258F" : field == 0x31 ? "V0.02.02"
                                                                               : "V2.01.07";
            std::vector<std::uint8_t> reply = {field, static_cast<std::uint8_t>(text.size())};
            reply.insert(reply.end(), text.begin(), text.end());
            queue(0x20, reply);
        } else if (type == 0x08 && field != 0x79 && std::find(p.begin(), p.end(), std::uint8_t{0x43}) != p.end()) {
            // A data frame field anywhere in the packet; the call options'
            // values can hold the same byte.
            queue(0x20, {0x43}); // a data frame taken for sending
        } else if (field == 0x7E) {
            queue(0x00, {0x17, 0x04}); // unknown command
        } else if (lateField != 0 && type == 0x00 && field == lateField) {
            const std::size_t before = m_out.size();
            queue(0x00, {field, 0x00});
            m_late.assign(m_out.begin() + static_cast<std::ptrdiff_t>(before), m_out.end());
            m_out.resize(before);
            m_lateLeftUs = lateUs;
            if (lateOnce) {
                lateField = 0;
                lateOnce = false;
            }
        } else if (farEndAnswer && type == 0x00) {
            farEndAnswer = false;
            queue(0x30, {field, 0x00});
        } else {
            queue(0x00, {field, 0x00});
        }
    }

    // Moves the replies just queued from @p before on where a resting or
    // in-order chip sends them.
    void order(const std::vector<std::uint8_t> &p, std::size_t before, bool behind)
    {
        const bool lowPower = p.size() > 2 && p[0] == 0x00 && p[1] == 0x15;
        std::vector<std::uint8_t> fresh(m_out.begin() + static_cast<std::ptrdiff_t>(before), m_out.end());
        if (restAnswersOnWake && lowPower && p[2] != 0x00) {
            m_out.resize(before);
            m_restAnswer = fresh;
        } else if (restAnswersOnWake && lowPower && !m_restAnswer.empty() && !fresh.empty()) {
            m_out.resize(before);
            m_out.insert(m_out.end(), m_restAnswer.begin(), m_restAnswer.end());
            m_restAnswer.clear();
            m_late = fresh;
            m_lateLeftUs = wakeLateUs;
        } else if (behind) {
            m_out.resize(before);
            m_late.insert(m_late.end(), fresh.begin(), fresh.end());
        }
    }

    std::vector<std::uint8_t> m_in;
    std::vector<std::uint8_t> m_restAnswer;
    std::deque<std::uint8_t> m_out;
    std::vector<std::uint8_t> m_late;
    unsigned m_lateLeftUs = 0;
};
