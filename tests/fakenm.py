# Drives the python-dbusmock NetworkManager template on $DBUS_SYSTEM_BUS_ADDRESS.
# usage: fakenm.py setup | ethernet | vpn-add | kill-check
import sys, dbus
bus = dbus.SystemBus()
nm = bus.get_object("org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager")
mock = dbus.Interface(nm, "org.freedesktop.DBus.Mock")
cmd = sys.argv[1]
if cmd == "setup":
    mock.SetNetworkingEnabled(True)
    dev = mock.AddWiFiDevice("wlan0", "wlan0", 30)  # DISCONNECTED
    # name, ssid, bssid, mode 2 = infra, freq, rate, strength, security (0x100 = KEY_MGMT_PSK)
    mock.AddAccessPoint(dev, "ap1", "CasaKx", "00:11:22:33:44:01", 2, 2437, 54000, 82, 0x100)
    mock.AddAccessPoint(dev, "ap2", "Vizinho", "00:11:22:33:44:02", 2, 2412, 54000, 41, 0x100)
    mock.AddAccessPoint(dev, "ap3", "CafeAberto", "00:11:22:33:44:03", 2, 5180, 54000, 63, 0)
    # Vizinho was used before: a saved profile exists, no password needed
    mock.AddWiFiConnection(dev, "savedviz", "Vizinho", "wpa-psk")
    nm.Set("org.freedesktop.NetworkManager", "WirelessEnabled", True,
           dbus_interface="org.freedesktop.DBus.Properties")
    print(dev)
elif cmd == "ethernet":
    # wired link, active and primary, 1000 Mb/s
    dev = mock.AddEthernetDevice("eth0", "eth0", 100)
    s = dbus.Dictionary({
        "connection": dbus.Dictionary({"id": "Wired connection 1", "type": "802-3-ethernet",
                                       "uuid": "22222222-2222-3333-4444-555555555555"}, signature="sv"),
    }, signature="sa{sv}")
    st = bus.get_object("org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager/Settings")
    conn = dbus.Interface(st, "org.freedesktop.NetworkManager.Settings").AddConnection(s)
    act = mock.AddActiveConnection([dev], conn, "/", "eth", 2)
    dm = dbus.Interface(bus.get_object("org.freedesktop.NetworkManager", dev), "org.freedesktop.DBus.Mock")
    dm.UpdateProperties("org.freedesktop.NetworkManager.Device.Wired", {"Speed": dbus.UInt32(1000)})
    mock.AddProperty("org.freedesktop.NetworkManager", "PrimaryConnection", dbus.ObjectPath(act))
    ip4 = "/org/freedesktop/NetworkManager/IP4Config/7"
    mock.AddObject(ip4, "org.freedesktop.NetworkManager.IP4Config", {
        "AddressData": dbus.Array([dbus.Dictionary({"address": "192.168.0.42", "prefix": dbus.UInt32(24)}, signature="sv")], signature="a{sv}"),
        "Gateway": "192.168.0.1",
        "NameserverData": dbus.Array([dbus.Dictionary({"address": "192.168.0.1"}, signature="sv")], signature="a{sv}"),
    }, [])
    for k, v in (("Ip4Config", dbus.ObjectPath(ip4)), ("HwAddress", "52:54:00:12:34:56"), ("State", dbus.UInt32(100))):
        try:
            dm.UpdateProperties("org.freedesktop.NetworkManager.Device", {k: v})
        except dbus.exceptions.DBusException:
            dm.AddProperty("org.freedesktop.NetworkManager.Device", k, v)
    print(dev)
elif cmd == "vpn-add":
    s = dbus.Dictionary({
        "connection": dbus.Dictionary({"id": "Trabalho VPN", "type": "vpn",
                                       "uuid": "11111111-2222-3333-4444-555555555555"}, signature="sv"),
        "vpn": dbus.Dictionary({"service-type": "org.freedesktop.NetworkManager.openvpn"}, signature="sv"),
    }, signature="sa{sv}")
    st = bus.get_object("org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager/Settings")
    print(dbus.Interface(st, "org.freedesktop.NetworkManager.Settings").AddConnection(s))
elif cmd == "wifi-up":
    # Wi-Fi on the saved "Vizinho" profile: active, primary, AP + IPv4 on the card
    dev = sys.argv[2]
    W = "org.freedesktop.NetworkManager.Device.Wireless"
    dprops = dbus.Interface(bus.get_object("org.freedesktop.NetworkManager", dev), "org.freedesktop.DBus.Properties")
    ap = [p for p in dprops.Get(W, "AccessPoints") if bytes(dbus.Interface(bus.get_object(
        "org.freedesktop.NetworkManager", p), "org.freedesktop.DBus.Properties").Get(
        "org.freedesktop.NetworkManager.AccessPoint", "Ssid")) == b"Vizinho"][0]
    conn = "/org/freedesktop/NetworkManager/Settings/savedviz"
    act = mock.AddActiveConnection([dev], conn, ap, "wifi", 2)
    try:
        mock.AddProperty("org.freedesktop.NetworkManager", "PrimaryConnection", dbus.ObjectPath(act))
    except dbus.exceptions.DBusException:
        mock.UpdateProperties("org.freedesktop.NetworkManager", {"PrimaryConnection": dbus.ObjectPath(act)})
    ip4 = "/org/freedesktop/NetworkManager/IP4Config/9"
    mock.AddObject(ip4, "org.freedesktop.NetworkManager.IP4Config", {
        "AddressData": dbus.Array([dbus.Dictionary({"address": "192.168.1.77", "prefix": dbus.UInt32(24)}, signature="sv")], signature="a{sv}"),
        "Gateway": "192.168.1.1",
        "NameserverData": dbus.Array([dbus.Dictionary({"address": "192.168.1.1"}, signature="sv")], signature="a{sv}"),
    }, [])
    dm = dbus.Interface(bus.get_object("org.freedesktop.NetworkManager", dev), "org.freedesktop.DBus.Mock")
    for i, k, v in ((W, "ActiveAccessPoint", dbus.ObjectPath(ap)), (W, "Bitrate", dbus.UInt32(866000)),
                    ("org.freedesktop.NetworkManager.Device", "Ip4Config", dbus.ObjectPath(ip4)),
                    ("org.freedesktop.NetworkManager.Device", "State", dbus.UInt32(100))):
        try:
            dm.UpdateProperties(i, {k: v})
        except dbus.exceptions.DBusException:
            dm.AddProperty(i, k, v)
    print(act)
elif cmd == "settings":
    # every profile: id type autoconnect ipv4 method/addresses ipv6 method
    st = dbus.Interface(bus.get_object("org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager/Settings"),
                        "org.freedesktop.NetworkManager.Settings")
    for p in st.ListConnections():
        s = dbus.Interface(bus.get_object("org.freedesktop.NetworkManager", p),
                           "org.freedesktop.NetworkManager.Settings.Connection").GetSettings()
        c = s["connection"]; v4 = s.get("ipv4", {}); v6 = s.get("ipv6", {})
        print("|".join([str(c["id"]), str(c["type"]), str(bool(c.get("autoconnect", True))), str(v4.get("method")),
                        ",".join("%s/%d" % (a["address"], a["prefix"]) for a in v4.get("address-data", [])),
                        str(v4.get("gateway", "")), str(v6.get("method"))]))
