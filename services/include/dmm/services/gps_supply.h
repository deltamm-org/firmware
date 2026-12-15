// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#pragma once

#include <cstdint>

namespace dmm::services {

/// Switches the GPS receiver's supply and its serial link in a safe order,
/// and restarts a receiver that has gone silent.
///
/// The supply is switched elsewhere, which reports each switch back
/// (switched()). The link opens only once the supply is reported on and
/// closes before the supply is asked off, so the link never drives an
/// unpowered receiver. The supply stays off at least MinOffMs before it is
/// switched on again, so the receiver starts from a full power-on reset.
/// A receiver that sends nothing for SilentMs while it should run gets its
/// supply switched off and on again, at most MaxRestarts times until it
/// sends positions again. All times are milliseconds on one monotonic clock.
class GpsSupply
{
public:
    enum class Action : std::uint8_t
    {
        None,
        SwitchOn,  // ask for the supply on
        SwitchOff, // close the link if open, then ask for the supply off
        OpenLink,  // the supply is on: open the link
        Restart,   // the receiver went silent: close the link, ask for the supply off
        GiveUp,    // still silent after MaxRestarts restarts: left as it is
    };

    /// No data for this long while the link is open counts as silence.
    static constexpr std::uint32_t SilentMs = 5'000;
    /// The shortest time the supply stays off: long enough for the
    /// receiver's supply to drain, so it starts from a full power-on reset
    /// with its start-up text. An assumption, not a measured value.
    static constexpr std::uint32_t MinOffMs = 10'000;
    /// The time between the supply's report and opening the link, for the
    /// supply to settle before the link drives the receiver's input.
    static constexpr std::uint32_t SettleMs = 100;
    /// A switch not reported by then is asked for again.
    static constexpr std::uint32_t AnswerTimeoutMs = 30'000;
    /// Restarts in a row without a position in between.
    static constexpr std::uint8_t MaxRestarts = 3;

    /// The supply counts as off since @p now.
    explicit GpsSupply(std::uint32_t now) : m_offSince(now) {}

    /// Whether the receiver should run. Switching it on starts the count of
    /// restarts from zero.
    void setWanted(bool on);
    /// The supply was switched as asked, at @p now.
    void switched(bool on, std::uint32_t now);
    /// The last SwitchOn, SwitchOff or Restart could not be passed on; it
    /// stays pending and is asked for again at the next update().
    void notSent();
    /// Bytes arrived from the receiver at @p now.
    void data(std::uint32_t now);
    /// A position sentence arrived, with or without a fix: the receiver
    /// works, and the count of restarts starts from zero. Only silence (no
    /// bytes at all) leads to a restart, never a missing fix.
    void position();

    /// What to do now. Each action is returned once.
    Action update(std::uint32_t now);

    bool linkOpen() const { return m_linkOpen; }
    /// Restarts since the receiver last sent a position.
    std::uint8_t restarts() const { return m_restarts; }

private:
    enum class Pending : std::uint8_t
    {
        None,
        On,
        Off,
    };

    Action ask(bool on, std::uint32_t now, Action action);

    bool m_wanted = false;
    bool m_supplyOn = false;
    bool m_linkOpen = false;
    bool m_restarting = false;
    bool m_gaveUp = false;
    Pending m_pending = Pending::None;
    bool m_resend = false;
    std::uint32_t m_askedAt = 0;
    std::uint32_t m_offSince;
    std::uint32_t m_onSince = 0;
    std::uint32_t m_lastData = 0;
    std::uint8_t m_restarts = 0;
};

} // namespace dmm::services
