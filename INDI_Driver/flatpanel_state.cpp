/*
 * flatpanel_state.cpp
 * Pure desired-state logic for the DarkSkyGeek wireless flat panel INDI driver.
 *
 * Licensed under the MIT License. See the accompanying LICENSE file for terms.
 */

#include "flatpanel_state.h"

#include <algorithm>

FlatPanelState::FlatPanelState(uint16_t savedLastNonZero)
{
    initialize(savedLastNonZero);
}

uint16_t FlatPanelState::clampBrightness(uint16_t value)
{
    return std::min<uint16_t>(value, MAX_BRIGHTNESS);
}

uint16_t FlatPanelState::clampLastNonZero(uint16_t value)
{
    return std::clamp<uint16_t>(value, 1, MAX_BRIGHTNESS);
}

void FlatPanelState::initialize(uint16_t savedLastNonZero)
{
    m_lightOn = false;
    m_lastNonZero = clampLastNonZero(savedLastNonZero);
    m_brightness = m_lastNonZero;
}

uint16_t FlatPanelState::onTarget() const
{
    return (m_brightness > 0) ? m_brightness : m_lastNonZero;
}

void FlatPanelState::commitOn(uint16_t target)
{
    target = clampLastNonZero(target);
    m_lightOn = true;
    m_brightness = target;
    m_lastNonZero = target;
}

void FlatPanelState::commitOff()
{
    m_lightOn = false;
}

void FlatPanelState::setBrightnessWhileOff(uint16_t value)
{
    value = clampBrightness(value);
    m_brightness = value;
    if (value > 0)
        m_lastNonZero = value;
}

void FlatPanelState::commitBrightnessWhileOn(uint16_t value)
{
    value = clampBrightness(value);
    if (value == 0)
    {
        m_brightness = 0;
        m_lightOn = false;
    }
    else
    {
        m_brightness = value;
        m_lastNonZero = value;
    }
}

uint16_t FlatPanelState::reconnectTarget() const
{
    return m_lightOn ? onTarget() : 0;
}

void FlatPanelState::commitReconnectRestore(uint16_t target)
{
    if (!m_lightOn)
        return;
    target = clampLastNonZero(target);
    m_brightness = target;
    m_lastNonZero = target;
}
