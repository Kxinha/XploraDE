#!/usr/bin/env python3
"""Minimal greetd IPC server for tests: users from PASSWORDS env (u:p,u:p).
Logs each request type (and start_session cmd) to argv[2]; never logs secrets."""
import json, os, socket, struct, sys
path, log = sys.argv[1], sys.argv[2]
pw = dict(x.split(':', 1) for x in os.environ.get('PASSWORDS', 'tester:senha123').split(','))
try: os.unlink(path)
except FileNotFoundError: pass
s = socket.socket(socket.AF_UNIX); s.bind(path); s.listen(4)
def send(c, o):
    b = json.dumps(o).encode(); c.sendall(struct.pack('=I', len(b)) + b)
def recv(c):
    h = c.recv(4, socket.MSG_WAITALL)
    if len(h) < 4: return None
    n, = struct.unpack('=I', h); return json.loads(c.recv(n, socket.MSG_WAITALL))
def L(t):
    with open(log, 'a') as f: f.write(t + '\n')
while True:
    c, _ = s.accept(); user = None; authed = False
    while True:
        m = recv(c)
        if m is None: break
        t = m['type']; L(t)
        if t == 'create_session':
            user = m['username']; L('user ' + user)
            send(c, {'type': 'auth_message', 'auth_message_type': 'secret', 'auth_message': 'Password: '})
        elif t == 'post_auth_message_response':
            if pw.get(user) == m.get('response'): authed = True; send(c, {'type': 'success'})
            else: send(c, {'type': 'error', 'error_type': 'auth_error', 'description': 'pam'})
        elif t == 'start_session':
            L('cmd ' + json.dumps(m['cmd']))
            send(c, {'type': 'success'} if authed else {'type': 'error', 'error_type': 'error', 'description': 'no'})
        elif t == 'cancel_session':
            user = None; authed = False; send(c, {'type': 'success'})
    c.close()
