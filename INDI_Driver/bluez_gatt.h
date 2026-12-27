/*
 * bluez_gatt.h
 * Minimal BlueZ GATT client (via D-Bus) for the DarkSkyGeek wireless flat panel.
 *
 * Licensed under the MIT License. See the accompanying LICENSE file for terms.
 */

#pragma once

#include <gio/gio.h>

#include <cstdint>
#include <string>
#include <vector>

struct WfpDeviceInfo
{
    std::string address;
    std::string name;
    bool connected {false};
};

class BlueZGatt
{
    public:
        BlueZGatt();
        ~BlueZGatt();

        BlueZGatt(const BlueZGatt &) = delete;
        BlueZGatt &operator=(const BlueZGatt &) = delete;

        /**
         * Connect to the panel. If address is empty, scan for a device advertising
         * SERVICE_UUID or named DEVICE_NAME and connect to the first match.
         * On success the GATT characteristic is resolved and ready for I/O.
         */
        bool connect(const std::string &address, std::string &error);

        /** Disconnect from the device (best effort) and release D-Bus resources. */
        void disconnect();

        /** Ask BlueZ whether the remote Device1 is still connected. */
        bool isLinkUp(std::string &error) const;

        bool isConnected() const
        {
            return m_connected;
        }

        const std::string &deviceAddress() const
        {
            return m_address;
        }

        /** Write a 16-bit brightness value (0..1023) to the characteristic. */
        bool writeBrightness(uint16_t value, bool bigEndian, std::string &error);

        /** Read the characteristic's raw 16-bit value. */
        bool readBrightness(uint16_t &value, bool bigEndian, std::string &error);

        /** Scan for nearby flat panels for timeoutMs and return matching devices. */
        std::vector<WfpDeviceInfo> scan(int timeoutMs, std::string &error);

        static constexpr const char *SERVICE_UUID =
            "0d389e0f-25dc-4070-9135-400b81e543ce";
        static constexpr const char *CHARACTERISTIC_UUID =
            "2a0f87c9-7270-4c3e-aaa3-647961dfffa3";
        static constexpr const char *DEVICE_NAME = "DarkSkyGeek Calibrator";

    private:
        bool ensureBus(std::string &error);
        void closeBus();

        GVariant *getManagedObjects(std::string &error) const;
        bool findAdapter(GVariant *objects, std::string &path) const;
        bool findDevice(GVariant *objects, const std::string &wantedAddress,
                        std::string &path, std::string &address, std::string &name) const;
        bool findCharacteristic(GVariant *objects, const std::string &devicePath,
                                std::string &charPath) const;
        bool startDiscovery(const std::string &adapterPath, std::string &error);
        void stopDiscovery(const std::string &adapterPath);

        GDBusConnection *m_bus {nullptr};
        std::string m_devicePath;
        std::string m_charPath;
        std::string m_address;
        bool m_connected {false};
};
