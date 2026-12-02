"""Radar-only live page.   python radar_view.py [board-ip]   ->  http://localhost:8095
Standard library only. Serves radar.html and relays the board's /api/state."""
import sys, urllib.request, webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
BOARD = ARGS[0] if ARGS else "192.168.8.20"
PAGE = Path(__file__).with_name("radar.html")


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        code, kind = 200, "text/html; charset=utf-8"
        if self.path == "/":
            body = PAGE.read_bytes()
        elif self.path == "/api/state":
            kind = "application/json"
            try:
                with urllib.request.urlopen(f"http://{BOARD}/api/state", timeout=3) as r:
                    body = r.read()
            except OSError:
                code, body = 502, b"{}"
        else:
            code, body = 404, b"not found"
        try:
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except ConnectionError:
            pass

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    server = ThreadingHTTPServer(("127.0.0.1", 8095), Handler)
    print(f"Radar page: http://localhost:8095   (board {BOARD})   Ctrl+C to stop", flush=True)
    if "--no-open" not in sys.argv:
        webbrowser.open("http://localhost:8095")
    server.serve_forever()
