# Plays an app (like OBS/Chrome) against org.freedesktop.portal.* on the session bus.
# usage: portalclient.py shot | cast [seconds]
import sys, os, subprocess, dbus
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib
DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
portal = bus.get_object("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop")
loop = GLib.MainLoop()
sender = bus.get_unique_name()[1:].replace(".", "_")
n = [0]
def request(method, *args, opts=None):
    n[0] += 1
    tok = "t%d" % n[0]
    opts = dict(opts or {}); opts["handle_token"] = tok
    path = "/org/freedesktop/portal/desktop/request/%s/%s" % (sender, tok)
    res = {}
    def got(code, results):
        res["code"] = int(code); res["r"] = results; loop.quit()
    bus.add_signal_receiver(got, "Response", "org.freedesktop.portal.Request", path=path)
    method(*args, dbus.Dictionary(opts, signature="sv"))
    GLib.timeout_add_seconds(20, loop.quit)
    loop.run()
    return res.get("code", -1), res.get("r", {})
cmd = sys.argv[1]
if cmd == "shot":
    s = dbus.Interface(portal, "org.freedesktop.portal.Screenshot")
    code, r = request(s.Screenshot, "", opts={"interactive": False})
    print("shot", code, r.get("uri", ""))
elif cmd == "cast":
    c = dbus.Interface(portal, "org.freedesktop.portal.ScreenCast")
    code, r = request(c.CreateSession, opts={"session_handle_token": "s1"})
    session = r["session_handle"]; print("session", code, session)
    code, r = request(c.SelectSources, dbus.ObjectPath(session), opts={"types": dbus.UInt32(1), "cursor_mode": dbus.UInt32(2)})
    print("select", code)
    code, r = request(c.Start, dbus.ObjectPath(session), "", opts={})
    print("start", code)
    if code != 0: sys.exit(1)
    node, props = r["streams"][0]
    print("stream", int(node), "%dx%d" % tuple(props["size"]))
    fd = c.OpenPipeWireRemote(dbus.ObjectPath(session), dbus.Dictionary({}, signature="sv")).take()
    out = os.environ.get("OUT", "/tmp")
    # grab frames through the fd the portal handed out, like a real sandboxed app
    p = subprocess.run(["gst-launch-1.0", "-q", "pipewiresrc", "fd=%d" % fd, "path=%d" % int(node),
        "num-buffers=%s" % (sys.argv[2] if len(sys.argv) > 2 else "3"), "!", "videoconvert", "!",
        "pngenc", "snapshot=false", "!", "multifilesink", "location=%s/t26-frame%%d.png" % out],
        pass_fds=[fd], timeout=30)
    print("gst", p.returncode)
    sys.stdout.flush()
    if len(sys.argv) > 3:
        import time; time.sleep(float(sys.argv[3]))
    dbus.Interface(bus.get_object("org.freedesktop.portal.Desktop", session), "org.freedesktop.portal.Session").Close()
    print("closed")
