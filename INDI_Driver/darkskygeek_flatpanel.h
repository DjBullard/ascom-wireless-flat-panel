/*
 * darkskygeek_flatpanel.h
 * INDI driver for the DarkSkyGeek wireless flat panel.
 *
 * Licensed under the MIT License. See the accompanying LICENSE file for terms.
 */

#pragma once

#include "bluez_gatt.h"
#include "flatpanel_state.h"

#include <defaultdevice.h>
#include <indipropertynumber.h>
#include <indipropertyswitch.h>
#include <indipropertytext.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

class BlueZConnection;

class DarkSkyGeekFlatPanel : public INDI::DefaultDevice
{
    public:
        DarkSkyGeekFlatPanel();
        ~DarkSkyGeekFlatPanel() override;

        const char *getDefaultName() override;
        bool initProperties() override;
        bool updateProperties() override;
        void TimerHit() override;
        bool ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n) override;
        bool ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n) override;
        bool ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n) override;
        bool saveConfigItems(FILE *fp) override;

    private:
        static constexpr uint16_t MAX_BRIGHTNESS = 1023;
        static constexpr uint16_t DEFAULT_BRIGHTNESS = 512;

        bool connectDevice();
        void disconnectDevice();
        bool handshake();
        bool applyOutput(uint16_t value);
        void refreshLightProperties();
        void updateBleStatus(const std::string &text, IPState state, bool force = false);
        void setLastBleError(const std::string &error);
        std::string lastBleError();
        void stopReconnectWorker();
        void beginReconnect();
        void reconnectWorker(std::string address, uint16_t targetBrightness, bool lightWasOn,
                             uint64_t generation);

        // Standard LightBox interface properties
        INDI::PropertySwitch LightSP {2};
        INDI::PropertyNumber LightIntensityNP {1};

        // Driver-specific properties
        INDI::PropertyText AddressTP {1};
        INDI::PropertyText StatusTP {1};
        INDI::PropertySwitch AutoSearchSP {2};
        INDI::PropertySwitch ByteOrderSP {2};
        INDI::PropertyNumber LastBrightnessNP {1};

        BlueZGatt m_gatt;
        BlueZConnection *m_connection {nullptr};

        FlatPanelState m_state;
        bool m_bigEndian {true};

        // Serializes BlueZGatt access between the INDI main thread and the
        // reconnect worker. Main-thread commands use try_lock so a slow BLE
        // reconnect never stalls the INDI event loop.
        std::mutex m_gattMutex;
        std::thread m_reconnectThread;
        std::atomic<bool> m_reconnecting {false};
        std::atomic<bool> m_stopReconnect {false};
        std::atomic<bool> m_reconnectFinished {false};
        std::atomic<uint64_t> m_reconnectGeneration {0};
        bool m_reconnectSucceeded {false};
        uint16_t m_reconnectTarget {0};
        std::mutex m_reconnectCvMutex;
        std::condition_variable m_reconnectCv;

        std::mutex m_bleErrorMutex;
        std::string m_lastBleError;
        std::string m_publishedBleStatus;
        IPState m_publishedBleState {IPS_IDLE};
};
