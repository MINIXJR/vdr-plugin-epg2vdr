#!/usr/bin/env python3
"""Fake epghttpd: server.py <port> <answer file>, the first part of the path selects the behaviour"""

import http.server
import sys
import time

TOKEN = "right-token"


class Handler(http.server.BaseHTTPRequestHandler):
    def reply(self, status, body):
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        with open(sys.argv[2], "rb") as file:
            answer = file.read()

        mode, _, path = self.path.lstrip("/").partition("/")

        if path != "data/timerconflicts":
            self.reply(404, b"{}")
        elif mode == "ok":
            right = self.headers.get("X-Epg2vdr-Token") == TOKEN
            self.reply(200 if right else 401, answer if right else b'{"result":{"state":401}}')
        elif mode == "err":
            self.reply(500, answer)
        elif mode == "html":
            self.reply(200, b"<html></html>")
        elif mode == "redirect":
            self.send_response(302)
            self.send_header("Location", "/ok/data/timerconflicts")
            self.end_headers()
        elif mode == "big":
            self.reply(200, b" " * (5 * 1024 * 1024) + answer)
        elif mode == "hang":
            time.sleep(20)
        elif mode == "slow":
            self.send_response(200)
            self.end_headers()
            for _ in range(40):
                self.wfile.write(b" ")
                self.wfile.flush()
                time.sleep(0.5)

    def log_message(self, *args):
        pass

    def handle_one_request(self):
        try:
            super().handle_one_request()
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True


http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), Handler).serve_forever()
