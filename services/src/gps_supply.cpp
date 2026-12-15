// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "dmm/services/gps_supply.h"

namespace dmm::services {

void GpsSupply::setWanted(bool on)
{
    if (on && !m_wanted) {
        m_restarts = 0;
        m_gaveUp = false;
    }
    m_wanted = on;
}

void GpsSupply::switched(bool on, std::uint32_t now)
{
    m_supplyOn = on;
    if (on) {
        m_onSince = now;
    } else {
        m_offSince = now;
        m_restarting = false;
    }
    if (m_pending == (on ? Pending::On : Pending::Off)) {
        m_pending = Pending::None;
    }
}

void GpsSupply::notSent()
{
    m_resend = true;
}

void GpsSupply::data(std::uint32_t now)
{
    m_lastData = now;
    m_gaveUp = false;
}

void GpsSupply::position()
{
    m_restarts = 0;
}

GpsSupply::Action GpsSupply::ask(bool on, std::uint32_t now, Action action)
{
    m_pending = on ? Pending::On : Pending::Off;
    m_askedAt = now;
    m_resend = false;
    return action;
}

GpsSupply::Action GpsSupply::update(std::uint32_t now)
{
    // A request stays pending until its switch is reported. One that could
    // not be passed on, or got no report in time, is asked for again.
    if (m_pending != Pending::None && (m_resend || now - m_askedAt >= AnswerTimeoutMs)) {
        const bool on = m_pending == Pending::On;
        return ask(on, now, on ? Action::SwitchOn : Action::SwitchOff);
    }
    if (m_wanted && m_linkOpen && !m_gaveUp && now - m_lastData >= SilentMs) {
        if (m_restarts >= MaxRestarts) {
            m_gaveUp = true;
            return Action::GiveUp;
        }
        ++m_restarts;
        m_restarting = true;
        m_linkOpen = false;
        return ask(false, now, Action::Restart);
    }
    if (!m_wanted || m_restarting) {
        if (m_linkOpen || ((m_supplyOn || m_pending == Pending::On) && m_pending != Pending::Off)) {
            m_linkOpen = false;
            return ask(false, now, Action::SwitchOff);
        }
        return Action::None;
    }
    if (m_supplyOn) {
        if (!m_linkOpen && m_pending == Pending::None && now - m_onSince >= SettleMs) {
            m_linkOpen = true;
            m_lastData = now;
            return Action::OpenLink;
        }
        return Action::None;
    }
    if (m_pending == Pending::None && now - m_offSince >= MinOffMs) {
        return ask(true, now, Action::SwitchOn);
    }
    return Action::None;
}

} // namespace dmm::services
