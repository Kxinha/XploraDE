#!/usr/bin/env python3
"""logind, polkitd and media players for the tests of src/bar/session.c.
Both buses are private. Commands come through /tmp/fs.ctl, what happens goes to /tmp/fs.log:
  sleep 1|0        PrepareForSleep      lock             Session.Lock
  auth USER...     polkitd asks         cancel           polkitd withdraws
  restart          polkitd gets a new name owner"""
import os, sys, threading, dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
LOG = open('/tmp/fs.log', 'a', buffering=1)
def log(*a): print(*a, file=LOG)
sysb, userb = dbus.SystemBus(private=True), dbus.SessionBus()
SESS = '/org/freedesktop/login1/session/_37'

class Manager(dbus.service.Object):
    @dbus.service.method('org.freedesktop.login1.Manager', 'ssss', 'h')
    def Inhibit(self, what, who, why, mode):
        r, w = os.pipe()
        log('inhibit', what, mode)
        def gone(fd, cond):
            log('released', what); os.close(fd); return False
        GLib.io_add_watch(r, GLib.IO_HUP, gone)
        fd = dbus.types.UnixFd(w); os.close(w)
        return fd
    @dbus.service.signal('org.freedesktop.login1.Manager', 'b')
    def PrepareForSleep(self, going): pass
class Session(dbus.service.Object):
    @dbus.service.method('org.freedesktop.login1.Session', 'ssu')
    def SetBrightness(self, sub, name, v): log('brightness', sub, name, v)
    @dbus.service.signal('org.freedesktop.login1.Session')
    def Lock(self): pass
class Authority(dbus.service.Object):
    agent = None
    @dbus.service.method('org.freedesktop.PolicyKit1.Authority', '(sa{sv})ss', '', sender_keyword='who')
    def RegisterAuthenticationAgent(self, subject, locale, path, who=None):
        Authority.agent = (who, path)
        log('agent', subject[0], subject[1].get('session-id'), path)

pkbus = dbus.SystemBus(private=True)
login = dbus.service.BusName('org.freedesktop.login1', sysb)
man, ses = Manager(sysb, '/org/freedesktop/login1'), Session(sysb, SESS)
Session(sysb, '/org/freedesktop/login1/session/auto')
pkname = dbus.service.BusName('org.freedesktop.PolicyKit1', pkbus)
auth = Authority(pkbus, '/org/freedesktop/PolicyKit1/Authority')

class Player(dbus.service.Object):
    def __init__(self, name, status):
        self.name, self.status, self.bus = name, status, dbus.SessionBus(private=True)
        self.bn = dbus.service.BusName('org.mpris.MediaPlayer2.' + name, self.bus)
        super().__init__(self.bus, '/org/mpris/MediaPlayer2')
    @dbus.service.method('org.freedesktop.DBus.Properties', 'ss', 'v')
    def Get(self, i, p): return self.status
    @dbus.service.method('org.mpris.MediaPlayer2.Player')
    def PlayPause(self):
        self.status = 'Paused' if self.status == 'Playing' else 'Playing'; log(self.name, 'PlayPause')
    @dbus.service.method('org.mpris.MediaPlayer2.Player')
    def Next(self): log(self.name, 'Next')
    @dbus.service.method('org.mpris.MediaPlayer2.Player')
    def Previous(self): log(self.name, 'Previous')
    @dbus.service.method('org.mpris.MediaPlayer2.Player')
    def Stop(self): self.status = 'Stopped'; log(self.name, 'Stop')
players = [Player('idleone', 'Stopped'), Player('music', 'Playing')]

def command(line):
    global pkbus, pkname, auth
    a = line.split()
    if not a: return
    if a[0] == 'sleep': man.PrepareForSleep(a[1] == '1')
    elif a[0] == 'lock': ses.Lock()
    elif a[0] == 'auth':
        who, path = Authority.agent
        o = pkbus.get_object(who, path, introspect=False)
        ids = dbus.Array([('unix-user', dbus.Dictionary({'uid': dbus.UInt32(int(u))}, signature='sv')) for u in a[1:]], signature='(sa{sv})')
        o.BeginAuthentication('org.test.action', 'Authentication is needed to run the test program as the super user', '',
            dbus.Dictionary({'command_line': '/usr/bin/true --test', 'polkit.message': 'x'}, signature='ss'), 'cookie-123', ids,
            dbus_interface='org.freedesktop.PolicyKit1.AuthenticationAgent', timeout=120,
            reply_handler=lambda: log('auth ok'), error_handler=lambda e: log('auth error', e.get_dbus_name()))
    elif a[0] == 'cancel':
        who, path = Authority.agent
        pkbus.get_object(who, path, introspect=False).CancelAuthentication('cookie-123',
            dbus_interface='org.freedesktop.PolicyKit1.AuthenticationAgent', reply_handler=lambda: None, error_handler=lambda e: log('cancel error', e))
    elif a[0] == 'spoof': # somebody who is not polkitd asks for a password
        who, path = Authority.agent
        o = sysb.get_object(who, path, introspect=False)
        ids = dbus.Array([('unix-user', dbus.Dictionary({'uid': dbus.UInt32(0)}, signature='sv'))], signature='(sa{sv})')
        o.BeginAuthentication('x', 'evil', '', dbus.Dictionary({}, signature='ss'), 'c', ids,
            dbus_interface='org.freedesktop.PolicyKit1.AuthenticationAgent',
            reply_handler=lambda: log('spoof ok'), error_handler=lambda e: log('spoof refused', e.get_dbus_name()))
    elif a[0] == 'restart':
        pkbus.release_name('org.freedesktop.PolicyKit1')
        auth.remove_from_connection()
        pkbus = dbus.SystemBus(private=True)
        auth = Authority(pkbus, '/org/freedesktop/PolicyKit1/Authority')
        pkname = dbus.service.BusName('org.freedesktop.PolicyKit1', pkbus)
os.path.exists('/tmp/fs.ctl') or os.mkfifo('/tmp/fs.ctl')
fd = os.open('/tmp/fs.ctl', os.O_RDWR | os.O_NONBLOCK)
def rd(f, c):
    for l in os.read(fd, 4096).decode().splitlines():
        try: command(l)
        except Exception as e: log('error', repr(e))
    return True
GLib.io_add_watch(fd, GLib.IO_IN, rd)
log('ready')
GLib.MainLoop().run()
