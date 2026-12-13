#!/usr/bin/env python3
"""Fake org.freedesktop.portal.Desktop FileChooser: OpenFile answers with the URI in argv[1]."""
import sys, dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName("org.freedesktop.portal.Desktop", bus)
URI = sys.argv[1]
LOG = sys.argv[2] if len(sys.argv) > 2 else "/tmp/portal.log"

class Req(dbus.service.Object):
    @dbus.service.signal("org.freedesktop.portal.Request", signature="ua{sv}")
    def Response(self, code, results): pass

class FC(dbus.service.Object):
    @dbus.service.method("org.freedesktop.portal.FileChooser", in_signature="ssa{sv}", out_signature="o",
                         sender_keyword="sender")
    def OpenFile(self, parent, title, opts, sender=None):
        tok = str(opts.get("handle_token", "t"))
        path = "/org/freedesktop/portal/desktop/request/%s/%s" % (sender[1:].replace(".", "_"), tok)
        with open(LOG, "a") as f:
            f.write("OpenFile %s filters=%d\n" % (title, len(opts.get("filters", []))))
        r = Req(bus, path)
        GLib.timeout_add(150, lambda: (r.Response(dbus.UInt32(0),
            {"uris": dbus.Array([URI], signature="s")}), False)[1])
        return dbus.ObjectPath(path)

FC(bus, "/org/freedesktop/portal/desktop")
GLib.MainLoop().run()
