// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/drivers/usb/cdc_acm.h"
#include "dmm/os/os.h"
#include "dmm/services/byte_channel.h"

namespace dmm::services {

/// A USB serial port as a byte channel.
class UsbChannel
{
public:
    explicit UsbChannel(drivers::usb::CdcAcm &port)
        : m_port(port)
    {
        port.notifyReceived(m_arrival);
    }
    UsbChannel(const UsbChannel &) = delete;
    UsbChannel &operator=(const UsbChannel &) = delete;

    bool isOpen() { return m_port.isOpen(); }
    std::size_t write(std::span<const std::uint8_t> data) { return m_port.write(data); }
    std::size_t read(std::span<std::uint8_t> data) { return m_port.read(data); }
    bool waitReadable(os::Ticks timeoutMs) { return m_arrival.wait(timeoutMs); }

private:
    // Called from the USB interrupt; kept until the next wait.
    class Arrival
    {
    public:
        void operator()() { m_notice.sendFromInterrupt(true); }
        bool wait(os::Ticks timeoutMs)
        {
            bool notice = false;
            return m_notice.receive(notice, timeoutMs);
        }

    private:
        os::Queue<bool, 1> m_notice;
    };

    drivers::usb::CdcAcm &m_port;
    Arrival m_arrival;
};

static_assert(ByteChannel<UsbChannel>);

} // namespace dmm::services
