/*
 * flatpanel_state.h
 * Pure desired-state logic for the DarkSkyGeek wireless flat panel INDI driver.
 *
 * The firmware has a single brightness register (0 = off) and resets it to 0
 * on BLE disconnect. This class models the separate software state that the
 * INDI driver exposes: light on/off, desired brightness, and the persisted
 * last non-zero brightness. It has no INDI or Bluetooth dependencies so it can
 * be unit tested on its own.
 *
 * Licensed under the MIT License. See the accompanying LICENSE file for terms.
 */

#pragma once

#include <cstdint>

class FlatPanelState
{
    public:
        static constexpr uint16_t MAX_BRIGHTNESS = 1023;
        static constexpr uint16_t DEFAULT_BRIGHTNESS = 512;

        explicit FlatPanelState(uint16_t savedLastNonZero = DEFAULT_BRIGHTNESS);

        /** Reset for a fresh connection: light off, brightness = saved last non-zero. */
        void initialize(uint16_t savedLastNonZero);

        bool lightOn() const
        {
            return m_lightOn;
        }
        uint16_t brightness() const
        {
            return m_brightness;
        }
        uint16_t lastNonZero() const
        {
            return m_lastNonZero;
        }

        /** Brightness to write when the user requests ON. */
        uint16_t onTarget() const;
        /** True when ON had to restore the last non-zero brightness because intensity was 0. */
        bool onRestoresLast() const
        {
            return m_brightness == 0;
        }
        /** Record a successfully verified ON write. */
        void commitOn(uint16_t target);

        /** Record a successfully verified OFF write (desired brightness is kept). */
        void commitOff();

        /** Set brightness while the light is OFF: remembered only, never lights the panel. */
        void setBrightnessWhileOff(uint16_t value);

        /** Record a successfully verified brightness change while the light is ON. */
        void commitBrightnessWhileOn(uint16_t value);

        /** Brightness to restore after a BLE reconnect: cached brightness if ON, else 0. */
        uint16_t reconnectTarget() const;
        /** Record a successfully verified reconnect restore. */
        void commitReconnectRestore(uint16_t target);

    private:
        static uint16_t clampBrightness(uint16_t value);
        static uint16_t clampLastNonZero(uint16_t value);

        bool m_lightOn {false};
        uint16_t m_brightness {DEFAULT_BRIGHTNESS};
        uint16_t m_lastNonZero {DEFAULT_BRIGHTNESS};
};
