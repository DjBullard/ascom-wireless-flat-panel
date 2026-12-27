/*
 * bluez_gatt.cpp
 * Minimal BlueZ GATT client (via D-Bus) for the DarkSkyGeek wireless flat panel.
 *
 * Communication uses the standard BlueZ D-Bus API (org.bluez Adapter1/Device1/
 * GattService1/GattCharacteristic1), so no external Bluetooth helper tools are
 * required beyond a running bluetoothd.
 *
 * Licensed under the MIT License. See the accompanying LICENSE file for terms.
 */

#include "bluez_gatt.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>

namespace
{

std::string errorText(GError *err)
{
    if (!err)
        return "unknown error";
    std::string msg = err->message ? err->message : "unknown error";
    g_error_free(err);
    return msg;
}

std::string trim(const std::string &s)
{
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
        start++;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
        end--;
    return s.substr(start, end - start);
}

bool asciiCaseEqual(const std::string &a, const std::string &b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

GVariant *getInterface(GVariant *interfaces, const char *name)
{
    return g_variant_lookup_value(interfaces, name, G_VARIANT_TYPE("a{sv}"));
}

std::string getStringProp(GVariant *iface, const char *key)
{
    GVariant *v = g_variant_lookup_value(iface, key, G_VARIANT_TYPE_STRING);
    if (!v)
        return {};
    std::string result = g_variant_get_string(v, nullptr);
    g_variant_unref(v);
    return result;
}

std::string getPathProp(GVariant *iface, const char *key)
{
    GVariant *v = g_variant_lookup_value(iface, key, G_VARIANT_TYPE_OBJECT_PATH);
    if (!v)
        return {};
    std::string result = g_variant_get_string(v, nullptr);
    g_variant_unref(v);
    return result;
}

bool stringArrayContains(GVariant *iface, const char *key, const std::string &needle)
{
    GVariant *arr = g_variant_lookup_value(iface, key, G_VARIANT_TYPE("as"));
    if (!arr)
        return false;

    bool found = false;
    GVariantIter iter;
    g_variant_iter_init(&iter, arr);
    const gchar *value = nullptr;
    while (g_variant_iter_next(&iter, "&s", &value))
    {
        if (value && asciiCaseEqual(value, needle))
        {
            found = true;
            break;
        }
    }
    g_variant_unref(arr);
    return found;
}

void forEachManagedObject(GVariant *reply,
                          const std::function<void(const std::string &, GVariant *)> &callback)
{
    GVariant *objects = g_variant_get_child_value(reply, 0);
    GVariantIter iter;
    g_variant_iter_init(&iter, objects);

    const gchar *path = nullptr;
    GVariant *interfaces = nullptr;
    while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &path, &interfaces))
    {
        callback(path ? path : "", interfaces);
        g_variant_unref(interfaces);
    }
    g_variant_unref(objects);
}

std::string objectName(GVariant *iface, const std::string &fallback)
{
    std::string name = getStringProp(iface, "Name");
    if (name.empty())
        name = getStringProp(iface, "Alias");
    return name.empty() ? fallback : name;
}

} // namespace

BlueZGatt::BlueZGatt() = default;

BlueZGatt::~BlueZGatt()
{
    disconnect();
}

bool BlueZGatt::ensureBus(std::string &error)
{
    if (m_bus)
        return true;

    GError *err = nullptr;
    m_bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &err);
    if (!m_bus)
    {
        error = "Could not connect to the system D-Bus (is bluetoothd running?): " + errorText(err);
        return false;
    }
    g_dbus_connection_set_exit_on_close(m_bus, FALSE);
    return true;
}

void BlueZGatt::closeBus()
{
    if (m_bus)
    {
        g_object_unref(m_bus);
        m_bus = nullptr;
    }
}

GVariant *BlueZGatt::getManagedObjects(std::string &error) const
{
    if (!m_bus)
    {
        error = "Not connected to D-Bus";
        return nullptr;
    }

    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        m_bus,
        "org.bluez",
        "/",
        "org.freedesktop.DBus.ObjectManager",
        "GetManagedObjects",
        nullptr,
        G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        nullptr,
        &err);

    if (!reply)
        error = "BlueZ GetManagedObjects failed: " + errorText(err);

    return reply;
}

bool BlueZGatt::findAdapter(GVariant *objects, std::string &path) const
{
    bool found = false;
    forEachManagedObject(objects, [&](const std::string &objPath, GVariant *interfaces)
    {
        if (found)
            return;
        GVariant *adapter = getInterface(interfaces, "org.bluez.Adapter1");
        if (adapter)
        {
            path = objPath;
            found = true;
            g_variant_unref(adapter);
        }
    });
    return found;
}

bool BlueZGatt::findDevice(GVariant *objects, const std::string &wantedAddress,
                           std::string &path, std::string &address, std::string &name) const
{
    bool found = false;
    forEachManagedObject(objects, [&](const std::string &objPath, GVariant *interfaces)
    {
        if (found)
            return;

        GVariant *dev = getInterface(interfaces, "org.bluez.Device1");
        if (!dev)
            return;

        std::string devAddress = getStringProp(dev, "Address");
        std::string devName = objectName(dev, devAddress);
        bool match = false;

        if (!wantedAddress.empty())
        {
            match = asciiCaseEqual(devAddress, wantedAddress);
        }
        else
        {
            match = stringArrayContains(dev, "ServiceUUIDs", SERVICE_UUID) ||
                    asciiCaseEqual(devName, DEVICE_NAME);
        }

        if (match)
        {
            path = objPath;
            address = devAddress;
            name = devName;
            found = true;
        }
        g_variant_unref(dev);
    });
    return found;
}

bool BlueZGatt::findCharacteristic(GVariant *objects, const std::string &devicePath,
                                   std::string &charPath) const
{
    // Collect all service object paths that implement our service UUID.
    std::vector<std::string> servicePaths;
    forEachManagedObject(objects, [&](const std::string &objPath, GVariant *interfaces)
    {
        GVariant *service = getInterface(interfaces, "org.bluez.GattService1");
        if (!service)
            return;
        if (asciiCaseEqual(getStringProp(service, "UUID"), SERVICE_UUID))
            servicePaths.push_back(objPath);
        g_variant_unref(service);
    });

    if (servicePaths.empty())
        return false;

    bool found = false;
    forEachManagedObject(objects, [&](const std::string &objPath, GVariant *interfaces)
    {
        if (found)
            return;
        if (objPath.rfind(devicePath + "/", 0) != 0)
            return;

        GVariant *chr = getInterface(interfaces, "org.bluez.GattCharacteristic1");
        if (!chr)
            return;

        if (asciiCaseEqual(getStringProp(chr, "UUID"), CHARACTERISTIC_UUID))
        {
            std::string servicePath = getPathProp(chr, "Service");
            if (std::find(servicePaths.begin(), servicePaths.end(), servicePath) != servicePaths.end())
            {
                charPath = objPath;
                found = true;
            }
        }
        g_variant_unref(chr);
    });
    return found;
}

bool BlueZGatt::startDiscovery(const std::string &adapterPath, std::string &error)
{
    // Best effort: filter discovery to our service UUID and LE transport.
    // Some adapters/BlueZ versions reject filters; fall back to unfiltered scan.
    {
        const gchar *uuids[] = {SERVICE_UUID, nullptr};
        GVariantBuilder builder;
        g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&builder, "{sv}", "UUIDs", g_variant_new_strv(uuids, 1));
        g_variant_builder_add(&builder, "{sv}", "Transport", g_variant_new_string("le"));
        GVariant *filter = g_variant_ref_sink(g_variant_builder_end(&builder));
        GVariant *params = g_variant_ref_sink(g_variant_new_tuple(&filter, 1));

        GError *err = nullptr;
        GVariant *reply = g_dbus_connection_call_sync(
            m_bus, "org.bluez", adapterPath.c_str(), "org.bluez.Adapter1",
            "SetDiscoveryFilter", params, nullptr, G_DBUS_CALL_FLAGS_NONE, 3000,
            nullptr, &err);
        if (reply)
            g_variant_unref(reply);
        else if (err)
            g_error_free(err);
        g_variant_unref(params);
        g_variant_unref(filter);
    }

    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        m_bus, "org.bluez", adapterPath.c_str(), "org.bluez.Adapter1",
        "StartDiscovery", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000,
        nullptr, &err);

    if (!reply)
    {
        std::string msg = errorText(err);
        if (msg.find("InProgress") != std::string::npos ||
            msg.find("In progress") != std::string::npos ||
            msg.find("already in progress") != std::string::npos)
        {
            // Discovery was already running; that is fine for our purposes.
            return true;
        }
        error = "Could not start Bluetooth discovery: " + msg;
        return false;
    }

    g_variant_unref(reply);
    return true;
}

void BlueZGatt::stopDiscovery(const std::string &adapterPath)
{
    if (!m_bus || adapterPath.empty())
        return;
    GVariant *reply = g_dbus_connection_call_sync(
        m_bus, "org.bluez", adapterPath.c_str(), "org.bluez.Adapter1",
        "StopDiscovery", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 3000,
        nullptr, nullptr);
    if (reply)
        g_variant_unref(reply);
}

bool BlueZGatt::connect(const std::string &rawAddress, std::string &error)
{
    if (m_connected)
        disconnect();

    if (!ensureBus(error))
        return false;

    const std::string wanted = trim(rawAddress);
    std::string lastError;

    GVariant *objects = getManagedObjects(lastError);
    if (!objects)
    {
        error = lastError;
        closeBus();
        return false;
    }

    std::string devPath, devAddress, devName;
    bool found = findDevice(objects, wanted, devPath, devAddress, devName);
    g_variant_unref(objects);

    if (!found)
    {
        std::string adapterPath;
        objects = getManagedObjects(lastError);
        if (objects)
        {
            findAdapter(objects, adapterPath);
            g_variant_unref(objects);
        }
        if (adapterPath.empty())
        {
            error = "No Bluetooth adapter found via BlueZ (is bluetoothd running?)";
            closeBus();
            return false;
        }

        std::string discoveryError;
        if (!startDiscovery(adapterPath, discoveryError))
        {
            error = discoveryError;
            closeBus();
            return false;
        }

        const gint64 deadline = g_get_monotonic_time() + 12000 * G_TIME_SPAN_MILLISECOND;
        while (g_get_monotonic_time() < deadline)
        {
            g_usleep(250 * 1000);
            objects = getManagedObjects(lastError);
            if (!objects)
                continue;
            found = findDevice(objects, wanted, devPath, devAddress, devName);
            g_variant_unref(objects);
            if (found)
                break;
        }
        stopDiscovery(adapterPath);

        if (!found)
        {
            error = wanted.empty()
                        ? "No wireless flat panel found while scanning (looking for service UUID 0d389e0f-25dc-4070-9135-400b81e543ce). Is the panel on and in range?"
                        : "Bluetooth device " + wanted + " was not found while scanning.";
            closeBus();
            return false;
        }
    }

    // Connect to the device, then wait for BlueZ to resolve its GATT database.
    {
        GError *err = nullptr;
        GVariant *reply = g_dbus_connection_call_sync(
            m_bus, "org.bluez", devPath.c_str(), "org.bluez.Device1",
            "Connect", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 25000,
            nullptr, &err);
        if (!reply)
        {
            std::string msg = errorText(err);
            bool alreadyConnected = msg.find("AlreadyConnected") != std::string::npos ||
                                    msg.find("Already Connected") != std::string::npos ||
                                    msg.find("already connected") != std::string::npos;
            if (!alreadyConnected)
            {
                error = "Failed to connect to " + devAddress + ": " + msg;
                closeBus();
                return false;
            }
        }
        else
        {
            g_variant_unref(reply);
        }
    }

    std::string charPath;
    bool gotChar = false;
    const gint64 deadline = g_get_monotonic_time() + 10000 * G_TIME_SPAN_MILLISECOND;
    while (g_get_monotonic_time() < deadline)
    {
        objects = getManagedObjects(lastError);
        if (objects)
        {
            gotChar = findCharacteristic(objects, devPath, charPath);
            g_variant_unref(objects);
            if (gotChar)
                break;
        }
        g_usleep(200 * 1000);
    }

    if (!gotChar)
    {
        GVariant *reply = g_dbus_connection_call_sync(
            m_bus, "org.bluez", devPath.c_str(), "org.bluez.Device1",
            "Disconnect", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 3000,
            nullptr, nullptr);
        if (reply)
            g_variant_unref(reply);
        error = "Connected to " + devAddress +
                " but its Brightness characteristic was not found (wrong device or GATT not resolved).";
        closeBus();
        return false;
    }

    m_devicePath = devPath;
    m_charPath = charPath;
    m_address = devAddress;
    m_connected = true;
    return true;
}

void BlueZGatt::disconnect()
{
    if (m_bus && !m_devicePath.empty())
    {
        GVariant *reply = g_dbus_connection_call_sync(
            m_bus, "org.bluez", m_devicePath.c_str(), "org.bluez.Device1",
            "Disconnect", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 4000,
            nullptr, nullptr);
        if (reply)
            g_variant_unref(reply);
    }

    m_connected = false;
    m_charPath.clear();
    m_devicePath.clear();
    m_address.clear();
    closeBus();
}

bool BlueZGatt::isLinkUp(std::string &error) const
{
    if (!m_connected || !m_bus || m_devicePath.empty())
    {
        error = "Not connected to a flat panel";
        return false;
    }

    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        m_bus, "org.bluez", m_devicePath.c_str(), "org.freedesktop.DBus.Properties",
        "Get", g_variant_new("(ss)", "org.bluez.Device1", "Connected"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 2500, nullptr, &err);

    if (!reply)
    {
        error = "BlueZ Connected property query failed: " + errorText(err);
        return false;
    }

    GVariant *wrapped = g_variant_get_child_value(reply, 0);
    GVariant *value = g_variant_get_variant(wrapped);
    bool connected = false;
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN))
        connected = g_variant_get_boolean(value) != FALSE;
    else
        error = "BlueZ Connected property has unexpected type";

    g_variant_unref(value);
    g_variant_unref(wrapped);
    g_variant_unref(reply);

    if (!connected && error.empty())
        error = "BlueZ reports the device is disconnected";
    return connected;
}

bool BlueZGatt::writeBrightness(uint16_t value, bool bigEndian, std::string &error)
{
    if (!m_connected || !m_bus || m_charPath.empty())
    {
        error = "Not connected to a flat panel";
        return false;
    }

    uint8_t raw[2];
    if (bigEndian)
    {
        raw[0] = static_cast<uint8_t>((value >> 8) & 0xff);
        raw[1] = static_cast<uint8_t>(value & 0xff);
    }
    else
    {
        raw[0] = static_cast<uint8_t>(value & 0xff);
        raw[1] = static_cast<uint8_t>((value >> 8) & 0xff);
    }

    GVariant *data = g_variant_ref_sink(
        g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, raw, sizeof(raw), 1));
    GVariantBuilder optionsBuilder;
    g_variant_builder_init(&optionsBuilder, G_VARIANT_TYPE("a{sv}"));
    GVariant *options = g_variant_ref_sink(g_variant_builder_end(&optionsBuilder));
    GVariant *children[2] = {data, options};
    GVariant *params = g_variant_ref_sink(g_variant_new_tuple(children, 2));

    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        m_bus, "org.bluez", m_charPath.c_str(), "org.bluez.GattCharacteristic1",
        "WriteValue", params, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000,
        nullptr, &err);

    g_variant_unref(params);
    g_variant_unref(options);
    g_variant_unref(data);

    if (!reply)
    {
        error = "BLE write failed: " + errorText(err);
        return false;
    }
    g_variant_unref(reply);
    return true;
}

bool BlueZGatt::readBrightness(uint16_t &value, bool bigEndian, std::string &error)
{
    if (!m_connected || !m_bus || m_charPath.empty())
    {
        error = "Not connected to a flat panel";
        return false;
    }

    GVariantBuilder optionsBuilder;
    g_variant_builder_init(&optionsBuilder, G_VARIANT_TYPE("a{sv}"));
    GVariant *options = g_variant_ref_sink(g_variant_builder_end(&optionsBuilder));
    GVariant *params = g_variant_ref_sink(g_variant_new_tuple(&options, 1));

    GError *err = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        m_bus, "org.bluez", m_charPath.c_str(), "org.bluez.GattCharacteristic1",
        "ReadValue", params, G_VARIANT_TYPE("(ay)"), G_DBUS_CALL_FLAGS_NONE,
        5000, nullptr, &err);

    g_variant_unref(params);
    g_variant_unref(options);

    if (!reply)
    {
        error = "BLE read failed: " + errorText(err);
        return false;
    }

    GVariant *bytes = g_variant_get_child_value(reply, 0);
    gsize len = 0;
    const guint8 *data = static_cast<const guint8 *>(
        g_variant_get_fixed_array(bytes, &len, 1));
    if (len < 2)
    {
        g_variant_unref(bytes);
        g_variant_unref(reply);
        error = "BLE read returned fewer than 2 bytes";
        return false;
    }

    value = bigEndian ? static_cast<uint16_t>((data[0] << 8) | data[1])
                      : static_cast<uint16_t>(data[0] | (data[1] << 8));
    g_variant_unref(bytes);
    g_variant_unref(reply);
    return true;
}

std::vector<WfpDeviceInfo> BlueZGatt::scan(int timeoutMs, std::string &error)
{
    std::vector<WfpDeviceInfo> found;
    if (!ensureBus(error))
        return found;

    std::string lastError;
    GVariant *objects = getManagedObjects(lastError);
    if (!objects)
    {
        error = lastError;
        return found;
    }

    std::string adapterPath;
    findAdapter(objects, adapterPath);
    g_variant_unref(objects);

    if (adapterPath.empty())
    {
        error = "No Bluetooth adapter found via BlueZ (is bluetoothd running?)";
        return found;
    }

    if (!startDiscovery(adapterPath, error))
        return found;

    std::map<std::string, WfpDeviceInfo> devices;
    const gint64 deadline = g_get_monotonic_time() + timeoutMs * G_TIME_SPAN_MILLISECOND;
    do
    {
        g_usleep(250 * 1000);
        objects = getManagedObjects(lastError);
        if (!objects)
            continue;

        forEachManagedObject(objects, [&](const std::string &, GVariant *interfaces)
        {
            GVariant *dev = getInterface(interfaces, "org.bluez.Device1");
            if (!dev)
                return;

            std::string address = getStringProp(dev, "Address");
            std::string name = objectName(dev, address);
            bool match = stringArrayContains(dev, "ServiceUUIDs", SERVICE_UUID) ||
                         asciiCaseEqual(name, DEVICE_NAME);
            if (match)
            {
                WfpDeviceInfo info;
                info.address = address;
                info.name = name;
                gboolean connected = FALSE;
                if (g_variant_lookup(dev, "Connected", "b", &connected))
                    info.connected = connected;
                devices[address] = info;
            }
            g_variant_unref(dev);
        });
        g_variant_unref(objects);
    } while (g_get_monotonic_time() < deadline);

    stopDiscovery(adapterPath);

    for (const auto &entry : devices)
        found.push_back(entry.second);
    return found;
}
