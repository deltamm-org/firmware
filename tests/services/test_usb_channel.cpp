// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/usb_channel.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using dmm::drivers::usb::CdcAcm;
using dmm::services::UsbChannel;

namespace {

constexpr std::uint8_t Out = 0x02;

// A controller that only hands over received packets.
class Controller final : public dmm::hal::UsbDeviceController
{
public:
    std::vector<std::uint8_t> packet;

    void start(dmm::hal::UsbDeviceEvents &) override {}
    void setAddress(std::uint8_t) override {}
    void closeEndpoints() override {}
    void openEndpoint(std::uint8_t, dmm::hal::UsbEndpointType, std::uint16_t) override {}
    std::size_t read(std::uint8_t, std::uint8_t *data, std::size_t capacity) override
    {
        const std::size_t n = std::min(capacity, packet.size());
        std::copy_n(packet.begin(), n, data);
        return n;
    }
    void armOut(std::uint8_t) override {}
    void write(std::uint8_t, const std::uint8_t *, std::size_t) override {}
    void stall(std::uint8_t) override {}
    void lock() override {}
    void unlock() override {}
};

} // namespace

TEST_CASE("USB channel: waiting ends when bytes arrive")
{
    Controller controller;
    CdcAcm port{0, 0x81, Out, 0x82};
    UsbChannel channel{port};
    port.onConfigured(controller);
    std::uint8_t in[8];

    CHECK_FALSE(channel.waitReadable(5));

    // Bytes that came before the wait end it at once.
    controller.packet = {'a', 'b'};
    port.onOut(Out);
    CHECK(channel.waitReadable(0));
    CHECK(channel.read(in) == 2);
    CHECK_FALSE(channel.waitReadable(0));

    // Bytes that come during it.
    std::thread host([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        port.onOut(Out);
    });
    CHECK(channel.waitReadable(5000));
    host.join();
    CHECK(channel.read(in) == 2);
}
