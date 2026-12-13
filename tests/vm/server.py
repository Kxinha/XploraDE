# Tiny HTTP server for the VM test: GET serves the given folder (cloud-init
# seed, scripts, the package), POST /r/<name> appends the body to <out>/<name>.
# Bound to 127.0.0.1 only; the VM reaches it as 10.0.2.2 (QEMU user network).
import http.server, os, sys

root, out, port = sys.argv[1], sys.argv[2], int(sys.argv[3])

class H(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k):
        super().__init__(*a, directory=root, **k)

    def do_POST(self):
        name = os.path.basename(self.path)
        if not self.path.startswith("/r/") or not name or name.startswith("."):
            self.send_error(404); return
        n = int(self.headers.get("Content-Length", 0))
        with open(os.path.join(out, name), "ab") as f:
            f.write(self.rfile.read(n))
        self.send_response(204); self.end_headers()

    def log_message(self, *a):
        pass

http.server.ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
