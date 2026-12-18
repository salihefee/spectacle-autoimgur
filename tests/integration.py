"""Exercise real inotify, multipart and PUT requests without a real server or desktop."""
import base64
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer

import dbus.service
import gi
from dbus.mainloop.glib import DBusGMainLoop

gi.require_version("GdkPixbuf", "2.0")
from gi.repository import GdkPixbuf, GLib

TEST_BIN, BIN = sys.argv[1:]
PNG = b"\x89PNG\r\n\x1a\n"
CLIENT = "test-client-123"


def png_fixture(index):
    image = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, 16 + index, 12)
    image.fill(0x3377bbff)
    return image.save_to_bufferv("png", [], [])[1]


def success(name):
    return json.dumps({"success": True, "data": {"link": f"https://i.imgur.com/{name}.png"}}).encode()


class Notifications(dbus.service.Object):
    def __init__(self):
        name = dbus.service.BusName("org.freedesktop.Notifications", bus=dbus.SessionBus(),
                                    do_not_queue=True)
        super().__init__(name, "/org/freedesktop/Notifications")
        self.calls = []

    @dbus.service.method("org.freedesktop.Notifications", in_signature="susssasa{sv}i",
                         out_signature="u", byte_arrays=True)
    def Notify(self, app, replaces, icon, title, body, actions, hints, timeout):
        self.calls.append((title, body, hints))
        return 1


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append((self.headers.get("Authorization"), body))
        index = len(self.server.requests) - 1
        if index == 0:
            self.server.started.set()
            self.server.release.wait(5)
        if index < len(self.server.replies):
            status, reply = self.server.replies[index]
        else:
            status, reply = 500, b"unexpected duplicate"
        self.send_response(status)
        self.send_header("Content-Length", str(len(reply)))
        self.end_headers()
        self.wfile.write(reply)
        if index == len(self.server.replies) - 1:
            self.server.finished.set()


class PutHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_PUT(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.requests.append((self.path, dict(self.headers), body))
        status = self.server.statuses[len(self.server.requests) - 1]
        self.send_response(status)
        self.send_header("Content-Length", "0")
        self.end_headers()
        if len(self.server.requests) == len(self.server.statuses):
            self.server.finished.set()


class Integration(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.home = Path(temp.name)
        self.watch = self.home / "Pictures/Screenshots"
        self.watch.mkdir(parents=True)
        self.env = dict(os.environ, HOME=temp.name, PATH=temp.name + ":" + os.environ["PATH"],
                        NO_PROXY="*", no_proxy="*", GIO_USE_VFS="local")
        for name in ("IMGUR_CLIENT_ID", "UPLOAD_URL", "PUBLIC_URL", "UPLOAD_CREDENTIALS", "NOTIFY"):
            self.env.pop(name, None)

    def test_arguments(self):
        for args in [[], [str(self.watch)], ["bad\nheader"], ["a", "b", "c"],
                     [str(self.home / "missing"), CLIENT], ["-d", str(self.watch)]]:
            result = subprocess.run([BIN, *args], env=self.env, capture_output=True, timeout=3)
            self.assertEqual(result.returncode, 1)
            self.assertNotIn(CLIENT.encode(), result.stdout + result.stderr)
        for args in [[CLIENT], [str(self.watch), CLIENT]]:
            with subprocess.Popen([BIN, *args], env=self.env, stdout=subprocess.PIPE) as proc:
                try:
                    self.assertEqual(proc.stdout.readline().decode(), f"Watching {self.watch}\n")
                finally:
                    proc.terminate()

    def test_own_server_arguments(self):
        good = dict(UPLOAD_URL="https://i.example.com/upload/", PUBLIC_URL="https://i.example.com/",
                    UPLOAD_CREDENTIALS="user:secret-pass")
        for bad in [dict(good, IMGUR_CLIENT_ID=CLIENT), dict(good, UPLOAD_URL="http://i.example.com/"),
                    dict(good, PUBLIC_URL="https://i.example.com"), dict(good, UPLOAD_CREDENTIALS="nocolon"),
                    dict(good, UPLOAD_CREDENTIALS="a:b\nc"), {"UPLOAD_URL": good["UPLOAD_URL"]},
                    dict(good, NOTIFY="maybe")]:
            result = subprocess.run([BIN], env=dict(self.env, **bad), capture_output=True, timeout=3)
            self.assertEqual(result.returncode, 1, bad)
            self.assertNotIn(b"secret-pass", result.stdout + result.stderr)
        for notify in ["", "1", "Off", "no"]:
            with subprocess.Popen([BIN], env=dict(self.env, **good, NOTIFY=notify),
                                  stdout=subprocess.PIPE) as proc:
                try:
                    self.assertEqual(proc.stdout.readline().decode(), f"Watching {self.watch}\n")
                finally:
                    proc.terminate()

    def test_notifications_disabled(self):
        helper = self.home / "wl-copy"
        helper.write_text('#!/bin/sh\ncat > "$HOME/link"\n')
        helper.chmod(0o755)
        notifications = Notifications()
        self.addCleanup(notifications.remove_from_connection)
        server = HTTPServer(("127.0.0.1", 0), PutHandler)
        self.addCleanup(server.server_close)
        server.requests = []
        server.statuses = [201]
        server.finished = threading.Event()
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        self.env.update(UPLOAD_URL=f"http://127.0.0.1:{server.server_port}/upload/",
                        PUBLIC_URL="https://i.example.com/", UPLOAD_CREDENTIALS="user:pass",
                        NOTIFY="0")
        with subprocess.Popen([TEST_BIN, "-d", self.watch], env=self.env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                self.assertTrue(proc.stdout.readline().startswith(b"Watching "))
                temp = self.home / "a.png"
                temp.write_bytes(png_fixture(0))
                temp.rename(self.watch / "a.png")
                self.assertTrue(server.finished.wait(5))
                # The success line follows the clipboard copy, where a
                # notification would be sent.
                self.assertEqual(proc.stdout.readline().split(b":")[0], b"Upload")
                self.assertEqual(proc.stdout.readline().split(b":")[0], b"Clipboard")
                self.assertEqual(proc.stdout.readline(), b"Uploaded screenshot and copied link.\n")
                for _ in range(30):
                    GLib.MainContext.default().iteration(False)
                    time.sleep(0.01)
                self.watch.rename(self.home / "moved")
                _, err = proc.communicate(timeout=4)
            finally:
                if proc.poll() is None:
                    proc.kill()
        self.assertTrue((self.home / "link").read_text().startswith("https://i.example.com/"))
        self.assertEqual(notifications.calls, [])
        self.assertNotIn(b"notification", err)

    def test_own_server_uploads(self):
        helper = self.home / "wl-copy"
        helper.write_text("""#!/bin/sh
test -z "$UPLOAD_CREDENTIALS$UPLOAD_URL$PUBLIC_URL" || exit 2
cat >> "$HOME/attempts"; echo >> "$HOME/attempts"
""")
        helper.chmod(0o755)
        notifications = Notifications()
        self.addCleanup(notifications.remove_from_connection)
        server = HTTPServer(("127.0.0.1", 0), PutHandler)
        self.addCleanup(server.server_close)
        server.requests = []
        server.statuses = [401, 201, 201]
        server.finished = threading.Event()
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        self.env.update(UPLOAD_URL=f"http://127.0.0.1:{server.server_port}/upload/",
                        PUBLIC_URL="https://i.example.com/", UPLOAD_CREDENTIALS="user:secret-pass")
        image = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, 32, 32)
        image.fill(0x3377bbff)
        jpeg = image.save_to_bufferv("jpeg", [], [])[1]
        files = [png_fixture(0), png_fixture(1), jpeg]
        with subprocess.Popen([TEST_BIN, "-d", self.watch], env=self.env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                self.assertTrue(proc.stdout.readline().startswith(b"Watching "))
                for name, data in zip(["a.png", "b.png", "c.jpg"], files):
                    temp = self.home / name
                    temp.write_bytes(data)
                    temp.rename(self.watch / name)
                self.assertTrue(server.finished.wait(5))
                for _ in range(300):
                    GLib.MainContext.default().iteration(False)
                    if len(notifications.calls) == 2:
                        break
                    time.sleep(0.01)
                self.watch.rename(self.home / "moved")
                out, err = proc.communicate(timeout=4)
            finally:
                if proc.poll() is None:
                    proc.kill()
        self.assertIn(b"Server returned HTTP 401", err)
        self.assertIn(f"Upload: {len(files[0])} bytes".encode(), out)
        self.assertNotIn(b"secret-pass", out + err)
        self.assertNotIn(b"i.example.com", out + err)
        auth = "Basic " + base64.b64encode(b"user:secret-pass").decode()
        names = []
        for (path, headers, body), data, kind in zip(server.requests, files, ["png", "png", "jpeg"]):
            match = re.fullmatch(r"/upload/([A-Za-z0-9_-]{22})\.(png|jpg)", path)
            self.assertTrue(match, path)
            self.assertEqual(match[2], "png" if kind == "png" else "jpg")
            self.assertEqual(headers["Authorization"], auth)
            self.assertEqual(headers["Content-Type"], "image/" + kind)
            self.assertNotIn("Expect", headers)
            self.assertEqual(body, data)
            names.append(path.removeprefix("/upload/"))
        self.assertEqual(len(set(names)), 3)
        self.assertEqual((self.home / "attempts").read_text().splitlines(),
                         ["https://i.example.com/" + name for name in names[1:]])
        self.assertEqual([call[0] for call in notifications.calls], ["Screenshot uploaded"] * 2)

    def test_removed_directory(self):
        self.env["IMGUR_CLIENT_ID"] = CLIENT
        with subprocess.Popen([BIN], env=self.env, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as proc:
            try:
                self.assertTrue(proc.stdout.readline().startswith(b"Watching "))
                self.watch.rmdir()
                _, err = proc.communicate(timeout=3)
            finally:
                if proc.poll() is None:
                    proc.kill()
            self.assertEqual(proc.returncode, 1)
            self.assertIn(b"unavailable", err)

    def test_jpeg_uploads(self):
        self.check_uploads("jpeg", 96, 320)

    def test_png_uploads(self):
        self.check_uploads("png", 320, 96)

    def check_uploads(self, fmt, source_width, source_height):
        helper = self.home / "wl-copy"
        helper.write_text("""#!/bin/sh
test -z "$IMGUR_CLIENT_ID" || exit 2
test "$#" -eq 2 && test "$1" = --type && test "$2" = text/plain || exit 3
link=$(cat)
echo "$link" >> "$HOME/attempts"
case "$link" in
  */first.png) exit 1 ;;
esac
""")
        helper.chmod(0o755)
        notifications = Notifications()
        self.addCleanup(notifications.remove_from_connection)
        image = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, source_width, source_height)
        image.fill(0x3377bbff)
        _, encoded = image.save_to_bufferv(fmt, [], [])
        server = HTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        server.requests = []
        server.started = threading.Event()
        server.release = threading.Event()
        server.finished = threading.Event()
        server.replies = [
            (200, success("first")), (429, success("error")), (200, b""),
            (200, b"{"), (200, success("bad").replace(b"true", b"false")),
            (200, success("bad").replace(b"i.imgur.com", b"example.org")),
            (200, b"x" * 70000), (200, success("last")), (429, b""),
        ]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        self.env.update(IMGUR_CLIENT_ID=CLIENT,
                        TEST_ENDPOINT=f"http://127.0.0.1:{server.server_port}/3/image")
        files = [png_fixture(i) for i in range(len(server.replies) - 1)]
        (self.watch / "old.png").write_bytes(files[0])
        with subprocess.Popen([TEST_BIN, "-d", self.watch], env=self.env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
            try:
                self.assertTrue(proc.stdout.readline().startswith(b"Watching "))
                # GNOME leaves the stream open. A partial IEND must not trigger a
                # request, but completing it must start one before close.
                first = self.watch / "first.png"
                with first.open("wb", buffering=0) as stream:
                    stream.write(files[0][:-1])
                    self.assertFalse(server.started.wait(0.15))
                    stream.write(files[0][-1:])
                    self.assertTrue(server.started.wait(2), "waiting for close instead of IEND")
                    first.rename(self.watch / "renamed.png")
                (self.watch / "truncated.png").write_bytes(files[0][:-1])
                (self.watch / "bad-chunk.png").write_bytes(
                    files[0][:8] + b"\xff" * 4 + files[0][12:])

                (self.watch / ".hidden.png").write_bytes(PNG)
                (self.watch / "wrong.jpg").write_bytes(PNG)
                (self.watch / "ignored.txt").write_bytes(PNG)
                (self.watch / "folder.png").mkdir()
                link = self.home / "link.png"
                link.symlink_to(self.watch / "old.png")
                link.rename(self.watch / link.name)
                fifo = self.home / "pipe.jpg"
                os.mkfifo(fifo)
                fifo.rename(self.watch / fifo.name)
                for i in range(1, len(server.replies) - 2):
                    (self.watch / f"{i}.png").write_bytes(files[i])
                temp = self.watch / ".save.tmp"
                temp.write_bytes(encoded)
                temp.rename(self.watch / f"private name.{fmt.upper()}")
                server.release.set()
                for _ in range(500):
                    GLib.MainContext.default().iteration(False)
                    if notifications.calls or proc.poll() is not None:
                        break
                    time.sleep(0.01)
                # A later close without a new write must not replay the last
                # upload, even after the success notification was delivered.
                with (self.watch / f"private name.{fmt.upper()}").open("ab"):
                    pass
                # A genuine overwrite is a new screenshot. Its POST also
                # confirms that all preceding close events were consumed.
                with (self.watch / "renamed.png").open("wb", buffering=0) as stream:
                    stream.write(files[-1])
                    self.assertTrue(server.finished.wait(3))
                    self.watch.rename(self.home / "moved")
                    out, err = proc.communicate(timeout=4)
            finally:
                server.release.set()
                if proc.poll() is None:
                    proc.kill()
            self.assertEqual(proc.returncode, 1, err)
            self.assertNotIn(b"Sanitizer", err)
            self.assertIn(b"moved", err)
            self.assertIn(b"HTTP 429", err)
            self.assertIn(b"copying the link failed", err)
            self.assertNotIn(CLIENT.encode(), out + err)
            self.assertNotIn(b"i.imgur.com", out + err)
            self.assertEqual(len(server.requests), len(server.replies), err)
            for auth, body in server.requests:
                self.assertEqual(auth, "Client-ID " + CLIENT)
                self.assertIn(b'name="image"', body)
                self.assertNotIn(b"private name", body)
            self.assertIn(files[0], server.requests[0][1])
            for i, (_, body) in enumerate(server.requests[1:-2], start=1):
                self.assertIn(files[i], body)
            self.assertIn(encoded, server.requests[-2][1])
            self.assertIn(files[-1], server.requests[-1][1])
            self.assertIn(b"new connections 0", out)
            self.assertIn(f"Upload: {len(files[0])} bytes".encode(), out)
            self.assertIn(b"Clipboard:", out)
            self.assertEqual(len(notifications.calls), 1, err)
            title, body, hints = notifications.calls[0]
            self.assertEqual(title, "Screenshot uploaded to Imgur")
            self.assertEqual(body, "Link copied to clipboard.")
            width, height, stride, alpha, bits, channels, pixels = hints["image-data"]
            self.assertEqual((width, height, alpha, bits, channels), (160, 160, True, 8, 4))
            # These fixtures scale down by half, with transparent padding on both sides.
            w, h = source_width // 2, source_height // 2
            left, top = (width - w) // 2, (height - h) // 2
            for y in range(height):
                row = pixels[y * stride + 3:y * stride + width * channels:channels]
                expected = bytearray(width)
                if top <= y < top + h:
                    expected[left:left + w] = bytes([255]) * w
                self.assertEqual(row, expected, f"alpha mismatch on row {y}")
            self.assertNotIn(b"Could not send desktop notification", err)
            self.assertEqual((self.home / "attempts").read_text().splitlines(),
                             ["https://i.imgur.com/first.png", "https://i.imgur.com/last.png"])


if __name__ == "__main__":
    DBusGMainLoop(set_as_default=True)
    unittest.main(argv=sys.argv[:1])
