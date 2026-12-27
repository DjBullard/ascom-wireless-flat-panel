/*
 * darkskygeek_flatpanel.cpp
 * INDI driver for the DarkSkyGeek wireless flat panel.
 *
 * Implements the standard INDI LightBox interface (LIGHTBOX_INTERFACE) so it
 * works with Ekos/KStars and other INDI flat-panel clients:
 *   FLAT_LIGHT_CONTROL   (FLAT_LIGHT_ON / FLAT_LIGHT_OFF)
 *   FLAT_LIGHT_INTENSITY (FLAT_LIGHT_INTENSITY_VALUE, 0..1023)
 *
 * Communication with the panel uses BlueZ over D-Bus (see bluez_gatt.cpp).
 *
 * Licensed under the MIT License. See the accompanying LICENSE file for terms.
 */

#include "darkskygeek_flatpanel.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <string>

#include <connectionplugins/connectioninterface.h>
#include <indilogger.h>

namespace
{

constexpr const char *DRIVER_NAME = "DarkSkyGeek Wireless Flat Panel";
constexpr const char *DRIVER_VERSION = "1.2";
constexpr uint16_t MAX_BRIGHTNESS = FlatPanelState::MAX_BRIGHTNESS;
constexpr uint16_t DEFAULT_BRIGHTNESS = FlatPanelState::DEFAULT_BRIGHTNESS;

std::string trimCopy(const std::string &s)
{
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
        start++;
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
        end--;
    return s.substr(start, end - start);
}

} // namespace

class BlueZConnection : public Connection::Interface
{
    public:
        BlueZConnection(INDI::DefaultDevice *dev,
                        std::function<bool()> connectFn,
                        std::function<void()> disconnectFn)
            : Connection::Interface(dev, CONNECTION_CUSTOM),
              m_connectFn(std::move(connectFn)),
              m_disconnectFn(std::move(disconnectFn))
        {
        }

        bool Connect() override
        {
            return m_connectFn();
        }

        bool Disconnect() override
        {
            m_disconnectFn();
            return true;
        }

        void Activated() override {}
        void Deactivated() override {}

        // INDI defines CONNECTION_SERIAL as "regular serial and bluetooth
        // connections". N.I.N.A./Pi'n'Stars' generic INDI client always selects
        // CONNECTION_SERIAL in its pre-connect step, so advertise that mode even
        // though the transport itself is BlueZ GATT.
        std::string name() override
        {
            return "CONNECTION_SERIAL";
        }

        std::string label() override
        {
            return "Bluetooth LE";
        }

    private:
        std::function<bool()> m_connectFn;
        std::function<void()> m_disconnectFn;
};

static std::unique_ptr<DarkSkyGeekFlatPanel> flatPanel(new DarkSkyGeekFlatPanel());

DarkSkyGeekFlatPanel::DarkSkyGeekFlatPanel()
{
    setVersion(1, 2);
}

DarkSkyGeekFlatPanel::~DarkSkyGeekFlatPanel()
{
    stopReconnectWorker();
    std::lock_guard<std::mutex> lock(m_gattMutex);
    m_gatt.disconnect();
}

const char *DarkSkyGeekFlatPanel::getDefaultName()
{
    return DRIVER_NAME;
}

bool DarkSkyGeekFlatPanel::initProperties()
{
    INDI::DefaultDevice::initProperties();

    // Standard LightBox interface properties
    LightSP[0].fill("FLAT_LIGHT_ON", "On", ISS_OFF);
    LightSP[1].fill("FLAT_LIGHT_OFF", "Off", ISS_ON);
    LightSP.fill(getDeviceName(), "FLAT_LIGHT_CONTROL", "Flat Light", MAIN_CONTROL_TAB,
                 IP_RW, ISR_1OFMANY, 0, IPS_IDLE);

    LightIntensityNP[0].fill("FLAT_LIGHT_INTENSITY_VALUE", "Value", "%.0f",
                             0, MAX_BRIGHTNESS, 1, DEFAULT_BRIGHTNESS);
    LightIntensityNP.fill(getDeviceName(), "FLAT_LIGHT_INTENSITY", "Brightness",
                          MAIN_CONTROL_TAB, IP_RW, 0, IPS_IDLE);

    // BLE device address (optional; empty = auto-discover by service UUID)
    AddressTP[0].fill("BLE_ADDRESS", "Address", "");
    AddressTP.fill(getDeviceName(), "BLE_ADDRESS", "BLE Device Address", CONNECTION_TAB,
                   IP_RW, 60, IPS_IDLE);
    defineProperty(AddressTP);

    // Human-readable BLE link status for diagnostics/INDI Control Panel.
    StatusTP[0].fill("STATUS", "Status", "Disconnected");
    StatusTP.fill(getDeviceName(), "BLE_STATUS", "BLE Status", CONNECTION_TAB,
                  IP_RO, 60, IPS_IDLE);
    defineProperty(StatusTP);
    m_publishedBleStatus = "Disconnected";
    m_publishedBleState = IPS_IDLE;

    // Standard serial-plugin property expected by generic INDI clients
    // (N.I.N.A./Pi'n'Stars sets DEVICE_AUTO_SEARCH=INDI_ENABLED before CONNECT).
    // Here it means: auto-discover the first flat panel when BLE_ADDRESS is empty.
    AutoSearchSP[0].fill("INDI_ENABLED", "Enabled", ISS_ON);
    AutoSearchSP[1].fill("INDI_DISABLED", "Disabled", ISS_OFF);
    AutoSearchSP.fill(getDeviceName(), "DEVICE_AUTO_SEARCH", "Auto Search", CONNECTION_TAB,
                      IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
    defineProperty(AutoSearchSP);

    // Byte order for the 16-bit brightness characteristic.
    // The stock firmware decodes big-endian: (data[0] << 8) + data[1].
    ByteOrderSP[0].fill("BIG_ENDIAN", "Big-endian (stock firmware)", ISS_ON);
    ByteOrderSP[1].fill("LITTLE_ENDIAN", "Little-endian", ISS_OFF);
    ByteOrderSP.fill(getDeviceName(), "BYTE_ORDER", "Brightness Byte Order", "Options",
                     IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
    defineProperty(ByteOrderSP);

    // Persisted last non-zero brightness, also used to restore the light after
    // an unexpected BLE link drop or when ON is requested at intensity 0.
    LastBrightnessNP[0].fill("VALUE", "Last non-zero brightness", "%.0f",
                             1, MAX_BRIGHTNESS, 1, DEFAULT_BRIGHTNESS);
    // Keep this readable/writable: libindi's config loader skips IP_RO
    // properties. Client writes are not handled in ISNewNumber, so the driver
    // remains the only writer of this value.
    LastBrightnessNP.fill(getDeviceName(), "LAST_BRIGHTNESS", "Last Non-Zero Brightness",
                          "Options", IP_RW, 60, IPS_IDLE);
    defineProperty(LastBrightnessNP);

    // Restore saved settings (these properties are all registered above).
    loadConfig(true, AddressTP.getName());
    loadConfig(true, AutoSearchSP.getName());
    loadConfig(true, ByteOrderSP.getName());
    loadConfig(true, LastBrightnessNP.getName());

    m_bigEndian = (ByteOrderSP.findOnSwitchIndex() == 0);
    const double savedLast = std::clamp(LastBrightnessNP[0].getValue(), 1.0,
                                        static_cast<double>(MAX_BRIGHTNESS));
    m_state.initialize(static_cast<uint16_t>(savedLast + 0.5));
    LightIntensityNP[0].setValue(m_state.brightness());
    LastBrightnessNP[0].setValue(m_state.lastNonZero());
    setLastBleError("");

    setDriverInterface(AUX_INTERFACE | LIGHTBOX_INTERFACE);

    m_connection = new BlueZConnection(
        this,
        [this]() { return connectDevice(); },
        [this]() { disconnectDevice(); });
    registerConnection(m_connection);

    addAuxControls();
    return true;
}

bool DarkSkyGeekFlatPanel::updateProperties()
{
    INDI::DefaultDevice::updateProperties();

    if (isConnected())
    {
        defineProperty(LightSP);
        defineProperty(LightIntensityNP);
        refreshLightProperties();
    }
    else
    {
        deleteProperty(LightSP);
        deleteProperty(LightIntensityNP);
    }

    return true;
}

void DarkSkyGeekFlatPanel::updateBleStatus(const std::string &text, IPState state, bool force)
{
    if (!StatusTP.getRegistered())
        return;
    if (!force && text == m_publishedBleStatus && state == m_publishedBleState)
        return;

    m_publishedBleStatus = text;
    m_publishedBleState = state;
    StatusTP[0].setText(text.c_str());
    StatusTP.setState(state);
    StatusTP.apply();
}

void DarkSkyGeekFlatPanel::setLastBleError(const std::string &error)
{
    std::lock_guard<std::mutex> lock(m_bleErrorMutex);
    m_lastBleError = error;
}

std::string DarkSkyGeekFlatPanel::lastBleError()
{
    std::lock_guard<std::mutex> lock(m_bleErrorMutex);
    return m_lastBleError;
}

bool DarkSkyGeekFlatPanel::connectDevice()
{
    stopReconnectWorker();
    m_reconnectGeneration.fetch_add(1);
    setLastBleError("");

    const std::string address = trimCopy(AddressTP[0].getText() ? AddressTP[0].getText() : "");
    const bool autoSearch = (AutoSearchSP.findOnSwitchIndex() == 0);

    if (address.empty() && !autoSearch)
    {
        const std::string msg = "BLE Device Address is empty and Auto Search is disabled";
        LOGF_ERROR("Connecting failed: %s.", msg.c_str());
        setLastBleError(msg);
        updateBleStatus("Error: " + msg, IPS_ALERT, true);
        return false;
    }

    if (address.empty())
        LOG_INFO("Connecting to wireless flat panel (auto-discover)...");
    else
        LOGF_INFO("Connecting to wireless flat panel at %s...", address.c_str());
    updateBleStatus("Connecting...", IPS_BUSY, true);

    std::string failure;
    std::string connectedAddress;
    {
        std::lock_guard<std::mutex> lock(m_gattMutex);
        std::string error;
        if (!m_gatt.connect(address, error))
        {
            failure = error.empty() ? "unknown Bluetooth connection error" : error;
        }
        else
        {
            connectedAddress = m_gatt.deviceAddress();
            LOGF_INFO("Connected to %s", connectedAddress.c_str());
            if (!handshake())
            {
                failure = "handshake failed after connecting";
                m_gatt.disconnect();
            }
        }
    }

    if (!failure.empty())
    {
        LOGF_ERROR("Connection failed: %s", failure.c_str());
        setLastBleError(failure);
        updateBleStatus("Error: " + failure, IPS_ALERT, true);
        return false;
    }

    updateBleStatus("Connected " + connectedAddress, IPS_OK, true);
    return true;
}

void DarkSkyGeekFlatPanel::disconnectDevice()
{
    const bool workerActive = m_reconnectThread.joinable() && m_reconnecting.load();

    // Signal any reconnect worker to stop. A generation bump makes the worker's
    // completion flags stale if it is still winding down.
    m_stopReconnect.store(true);
    m_reconnectCv.notify_all();
    m_reconnectGeneration.fetch_add(1);
    m_reconnectFinished.store(false);
    m_reconnectSucceeded = false;

    if (workerActive)
    {
        // Do not join here: a reconnect attempt can be blocked in a BlueZ
        // Connect call for many seconds. Return immediately for INDI
        // DISCONNECT; the worker notices the stop flag, closes the BLE link
        // before exiting, and will not publish completion state (generation
        // mismatch). connectDevice()/the destructor join any old worker.
        LOG_INFO("Disconnecting: canceling Bluetooth reconnect in the background.");
    }
    else
    {
        if (m_reconnectThread.joinable())
            m_reconnectThread.join();
        m_reconnecting.store(false);

        std::string disconnectedAddress;
        {
            std::lock_guard<std::mutex> lock(m_gattMutex);
            if (m_gatt.isConnected())
                disconnectedAddress = m_gatt.deviceAddress();
            m_gatt.disconnect();
        }
        if (!disconnectedAddress.empty())
            LOGF_INFO("Disconnected from %s", disconnectedAddress.c_str());
    }

    setLastBleError("");
    updateBleStatus("Disconnected", IPS_IDLE, true);
    m_state.commitOff();
}

bool DarkSkyGeekFlatPanel::handshake()
{
    // The firmware resets brightness to 0 when the BLE link drops, so the
    // panel is expected to be dark here. Write 0 and verify read-back both to
    // start from a known state and to prove the characteristic is usable.
    m_state.commitOff();
    return applyOutput(0);
}

bool DarkSkyGeekFlatPanel::applyOutput(uint16_t value)
{
    std::string error;
    if (!m_gatt.writeBrightness(value, m_bigEndian, error))
    {
        LOGF_ERROR("Failed to set brightness to %u: %s", value, error.c_str());
        setLastBleError(error);
        return false;
    }

    uint16_t actual = 0;
    if (!m_gatt.readBrightness(actual, m_bigEndian, error))
    {
        LOGF_ERROR("Failed to verify brightness %u: %s", value, error.c_str());
        setLastBleError(error);
        return false;
    }
    if (actual != value)
    {
        error = "brightness read-back mismatch: wrote " + std::to_string(value) +
                ", read " + std::to_string(actual);
        LOGF_ERROR("%s", error.c_str());
        setLastBleError(error);
        return false;
    }

    setLastBleError("");
    LOGF_DEBUG("Brightness %u written and verified by read-back.", value);
    return true;
}

void DarkSkyGeekFlatPanel::refreshLightProperties()
{
    LightSP.reset();
    LightSP[m_state.lightOn() ? 0 : 1].setState(ISS_ON);
    LightSP.setState(IPS_OK);
    LightSP.apply();

    LightIntensityNP[0].setValue(m_state.brightness());
    LightIntensityNP.setState(IPS_OK);
    LightIntensityNP.apply();

    LastBrightnessNP[0].setValue(m_state.lastNonZero());
    LastBrightnessNP.setState(IPS_OK);
    LastBrightnessNP.apply();
}

void DarkSkyGeekFlatPanel::stopReconnectWorker()
{
    m_stopReconnect.store(true);
    m_reconnectCv.notify_all();
    if (m_reconnectThread.joinable())
        m_reconnectThread.join();
    m_reconnecting.store(false);
    m_reconnectFinished.store(false);
    m_reconnectSucceeded = false;
}

void DarkSkyGeekFlatPanel::beginReconnect()
{
    if (m_reconnecting.exchange(true))
        return;
    if (m_reconnectThread.joinable())
        m_reconnectThread.join();

    m_stopReconnect.store(false);
    m_reconnectFinished.store(false);
    m_reconnectSucceeded = false;
    setLastBleError("");

    const std::string address = trimCopy(AddressTP[0].getText() ? AddressTP[0].getText() : "");
    const uint16_t target = m_state.reconnectTarget();
    const bool lightWasOn = m_state.lightOn();
    m_reconnectTarget = target;
    const uint64_t generation = m_reconnectGeneration.fetch_add(1) + 1;

    if (LightSP.getRegistered())
    {
        LightSP.setState(IPS_BUSY);
        LightSP.apply();
    }
    LOG_WARN("Bluetooth link lost; reconnecting and restoring the flat panel state...");
    updateBleStatus("Reconnecting...", IPS_BUSY, true);

    m_reconnectThread = std::thread(
        &DarkSkyGeekFlatPanel::reconnectWorker, this, address, target, lightWasOn, generation);
}

void DarkSkyGeekFlatPanel::reconnectWorker(std::string address, uint16_t targetBrightness,
                                           bool lightWasOn, uint64_t generation)
{
    unsigned int retryDelayMs = 1000;
    bool success = false;

    while (!m_stopReconnect.load())
    {
        std::string error;
        bool restored = false;
        {
            std::lock_guard<std::mutex> lock(m_gattMutex);
            if (m_stopReconnect.load())
                break;

            m_gatt.disconnect();
            if (m_gatt.connect(address, error))
            {
                if (m_stopReconnect.load())
                {
                    m_gatt.disconnect();
                    break;
                }

                std::string ioError;
                bool ok = m_gatt.writeBrightness(targetBrightness, m_bigEndian, ioError);
                uint16_t actual = 0;
                if (ok && !m_gatt.readBrightness(actual, m_bigEndian, ioError))
                    ok = false;
                if (ok && actual != targetBrightness)
                {
                    ok = false;
                    ioError = "brightness read-back mismatch: wrote " +
                              std::to_string(targetBrightness) + ", read " +
                              std::to_string(actual);
                }

                if (ok)
                {
                    LOGF_INFO("Reconnected to %s; restored brightness %u (%s), verified by read-back.",
                              m_gatt.deviceAddress().c_str(), targetBrightness,
                              lightWasOn ? "light ON" : "light OFF");
                    setLastBleError("");
                    restored = true;
                    success = true;
                }
                else
                {
                    LOGF_WARN("Reconnected but restoring state failed: %s", ioError.c_str());
                    setLastBleError(ioError);
                    m_gatt.disconnect();
                }
            }
            else
            {
                if (error.empty())
                    error = "unknown Bluetooth connection error";
                LOGF_WARN("Reconnect failed: %s", error.c_str());
                setLastBleError(error);
            }
        }

        if (restored)
            break;

        std::unique_lock<std::mutex> waitLock(m_reconnectCvMutex);
        if (m_reconnectCv.wait_for(waitLock, std::chrono::milliseconds(retryDelayMs),
                                   [this]() { return m_stopReconnect.load(); }))
            break;
        retryDelayMs = std::min<unsigned int>(retryDelayMs * 2, 5000);
    }

    if (m_stopReconnect.load())
    {
        std::lock_guard<std::mutex> lock(m_gattMutex);
        m_gatt.disconnect();
    }

    if (generation == m_reconnectGeneration.load())
    {
        m_reconnectSucceeded = success;
        m_reconnectFinished.store(true);
    }
    m_reconnecting.store(false);
}

void DarkSkyGeekFlatPanel::TimerHit()
{
    if (!isConnected())
        return;

    // Apply the results of a finished reconnect on the INDI main thread.
    if (m_reconnectFinished.exchange(false))
    {
        if (m_reconnectSucceeded)
        {
            m_reconnectSucceeded = false;
            m_state.commitReconnectRestore(m_reconnectTarget);
            refreshLightProperties();
            saveConfig(LightIntensityNP);
            saveConfig(LastBrightnessNP);

            std::string connectedAddress;
            {
                std::lock_guard<std::mutex> lock(m_gattMutex);
                if (m_gatt.isConnected())
                    connectedAddress = m_gatt.deviceAddress();
            }
            updateBleStatus(connectedAddress.empty() ? "Connected" : "Connected " + connectedAddress,
                            IPS_OK, true);
        }
    }

    if (m_reconnecting.load())
    {
        const std::string error = lastBleError();
        updateBleStatus(error.empty() ? "Reconnecting..." : "Reconnecting: " + error,
                        IPS_BUSY);
    }
    else
    {
        // Poll the BlueZ Device1.Connected property once per timer tick. If it
        // dropped, keep the INDI connection open and restore the PANEL in the
        // background. Use try_lock so commands in flight are never blocked.
        std::unique_lock<std::mutex> lock(m_gattMutex, std::try_to_lock);
        if (lock.owns_lock())
        {
            std::string linkError;
            bool linkUp = false;
            if (m_gatt.isConnected())
                linkUp = m_gatt.isLinkUp(linkError);
            else
                linkError = "driver is not connected to the BLE device";

            if (!linkUp)
            {
                lock.unlock();
                LOGF_WARN("BlueZ link check: %s", linkError.c_str());
                setLastBleError(linkError);
                beginReconnect();
            }
        }
    }

    SetTimer(getCurrentPollingPeriod());
}

bool DarkSkyGeekFlatPanel::ISNewSwitch(const char *dev, const char *name, ISState *states,
                                       char *names[], int n)
{
    if (dev != nullptr && !strcmp(dev, getDeviceName()))
    {
        if (LightSP.isNameMatch(name))
        {
            const int prevIndex = LightSP.findOnSwitchIndex();
            LightSP.update(states, names, n);
            const bool enable = (LightSP.findOnSwitchIndex() == 0);

            bool ok = false;
            bool restoredTarget = false;

            if (!isConnected())
            {
                LOG_ERROR("Cannot change flat light state: not connected.");
            }
            else if (m_reconnecting.load())
            {
                LOG_WARN("Cannot change flat light state while Bluetooth is reconnecting.");
            }
            else
            {
                std::unique_lock<std::mutex> lock(m_gattMutex, std::try_to_lock);
                if (!lock.owns_lock() || m_reconnecting.load())
                {
                    LOG_WARN("Cannot change flat light state: Bluetooth link is busy.");
                }
                else if (enable)
                {
                    const uint16_t target = m_state.onTarget();
                    restoredTarget = m_state.onRestoresLast();
                    ok = applyOutput(target);
                    if (ok)
                        m_state.commitOn(target);
                }
                else
                {
                    ok = applyOutput(0);
                    if (ok)
                        m_state.commitOff();
                }
            }

            if (ok)
            {
                refreshLightProperties();
                if (restoredTarget)
                {
                    LOGF_INFO("Flat light ON at restored last non-zero brightness %u.",
                              m_state.lastNonZero());
                }
                saveConfig(LastBrightnessNP);
                if (restoredTarget)
                    saveConfig(LightIntensityNP);
            }
            else
            {
                LightSP.reset();
                if (prevIndex >= 0)
                    LightSP[prevIndex].setState(ISS_ON);
                else
                    LightSP[m_state.lightOn() ? 0 : 1].setState(ISS_ON);
                LightSP.setState(IPS_ALERT);
                LightSP.apply();
            }
            return true;
        }

        if (AutoSearchSP.isNameMatch(name))
        {
            AutoSearchSP.update(states, names, n);
            AutoSearchSP.setState(IPS_OK);
            AutoSearchSP.apply();
            saveConfig(AutoSearchSP);
            LOGF_INFO("BLE auto search %s",
                      AutoSearchSP.findOnSwitchIndex() == 0 ? "enabled" : "disabled");
            return true;
        }

        if (ByteOrderSP.isNameMatch(name))
        {
            ByteOrderSP.update(states, names, n);
            m_bigEndian = (ByteOrderSP.findOnSwitchIndex() == 0);
            ByteOrderSP.setState(IPS_OK);
            ByteOrderSP.apply();
            saveConfig(ByteOrderSP);
            LOGF_INFO("Brightness byte order set to %s", m_bigEndian ? "big-endian" : "little-endian");
            return true;
        }
    }

    return INDI::DefaultDevice::ISNewSwitch(dev, name, states, names, n);
}

bool DarkSkyGeekFlatPanel::ISNewNumber(const char *dev, const char *name, double values[],
                                       char *names[], int n)
{
    if (dev != nullptr && !strcmp(dev, getDeviceName()) && LightIntensityNP.isNameMatch(name))
    {
        const double prevValue = LightIntensityNP[0].getValue();
        LightIntensityNP.update(values, names, n);

        const double requested = std::clamp(LightIntensityNP[0].getValue(), 0.0,
                                            static_cast<double>(MAX_BRIGHTNESS));
        const uint16_t brightness = static_cast<uint16_t>(requested + 0.5);

        bool ok = false;
        bool changedLightState = false;

        if (!isConnected())
        {
            LOG_ERROR("Cannot set brightness: not connected.");
        }
        else if (m_reconnecting.load())
        {
            LOG_WARN("Cannot set brightness while Bluetooth is reconnecting.");
        }
        else
        {
            std::unique_lock<std::mutex> lock(m_gattMutex, std::try_to_lock);
            if (!lock.owns_lock() || m_reconnecting.load())
            {
                LOG_WARN("Cannot set brightness: Bluetooth link is busy.");
            }
            else if (!m_state.lightOn())
            {
                // Light is off: remember the requested brightness for the next
                // ON without lighting the panel. Brightness 0 is accepted here
                // and ON will restore the last non-zero brightness instead.
                ok = true;
                m_state.setBrightnessWhileOff(brightness);
            }
            else if (brightness == 0)
            {
                // Turning the intensity down to 0 while ON turns the light OFF.
                ok = applyOutput(0);
                if (ok)
                {
                    m_state.commitBrightnessWhileOn(0);
                    changedLightState = true;
                }
            }
            else
            {
                ok = applyOutput(brightness);
                if (ok)
                    m_state.commitBrightnessWhileOn(brightness);
            }
        }

        if (ok)
        {
            LightIntensityNP[0].setValue(m_state.brightness());
            LightIntensityNP.setState(IPS_OK);
            LightIntensityNP.apply();

            LastBrightnessNP[0].setValue(m_state.lastNonZero());
            LastBrightnessNP.setState(IPS_OK);
            LastBrightnessNP.apply();

            if (changedLightState)
            {
                LightSP.reset();
                LightSP[1].setState(ISS_ON);
                LightSP.setState(IPS_OK);
                LightSP.apply();
                LOG_INFO("Brightness 0 written and verified; flat light marked OFF.");
            }
            saveConfig(LightIntensityNP);
            saveConfig(LastBrightnessNP);
        }
        else
        {
            LightIntensityNP[0].setValue(prevValue);
            LightIntensityNP.setState(IPS_ALERT);
            LightIntensityNP.apply();
        }
        return true;
    }

    return INDI::DefaultDevice::ISNewNumber(dev, name, values, names, n);
}

bool DarkSkyGeekFlatPanel::ISNewText(const char *dev, const char *name, char *texts[],
                                     char *names[], int n)
{
    if (dev != nullptr && !strcmp(dev, getDeviceName()) && AddressTP.isNameMatch(name))
    {
        AddressTP.update(texts, names, n);
        std::string address = trimCopy(AddressTP[0].getText() ? AddressTP[0].getText() : "");
        AddressTP[0].setText(address);
        AddressTP.setState(IPS_OK);
        AddressTP.apply();
        saveConfig(AddressTP);
        LOGF_INFO("BLE device address set to '%s'", address.empty() ? "(auto-discover)" : address.c_str());
        return true;
    }

    return INDI::DefaultDevice::ISNewText(dev, name, texts, names, n);
}

bool DarkSkyGeekFlatPanel::saveConfigItems(FILE *fp)
{
    INDI::DefaultDevice::saveConfigItems(fp);
    AddressTP.save(fp);
    AutoSearchSP.save(fp);
    ByteOrderSP.save(fp);
    LightIntensityNP.save(fp);
    LastBrightnessNP.save(fp);
    return true;
}
