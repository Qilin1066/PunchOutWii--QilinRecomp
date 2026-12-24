#!/usr/bin/env python3
"""cmake/fetch_file.cmake: a refused download is tried again, and the file's SHA-256 still decides."""
import argparse
import hashlib
import http.server
from pathlib import Path
import subprocess
import tempfile
import threading
import unittest

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cmake', default='cmake')
args = parser.parse_args()
root = Path(__file__).resolve().parents[2]
CONTENTS = b'the pinned file\n'


class Server(http.server.BaseHTTPRequestHandler):
    refuse = 0  # how many of the next requests are answered 503
    asked = 0

    def do_GET(self):
        Server.asked += 1
        if Server.refuse > 0:
            Server.refuse -= 1
            self.send_error(503)
            return
        self.send_response(200)
        self.send_header('Content-Length', str(len(CONTENTS)))
        self.end_headers()
        self.wfile.write(CONTENTS)

    def log_message(self, *_):
        pass


class FetchFile(unittest.TestCase):
    def setUp(self):
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Server)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.folder = tempfile.TemporaryDirectory()
        self.to = Path(self.folder.name, 'file.txt')
        Server.refuse = Server.asked = 0

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.folder.cleanup()

    def fetch(self, sha256):
        script = Path(self.folder.name, 'fetch.cmake')
        script.write_text('set(QILIN_FETCH_PAUSES 0 0 0)\ninclude("%s")\nqilin_fetch_file("http://127.0.0.1:%d/file" "%s" %s)\n' % (
            (root / 'cmake/fetch_file.cmake').as_posix(), self.server.server_port, self.to.as_posix(), sha256), encoding='utf-8')
        return subprocess.run([args.cmake, '-P', str(script)], capture_output=True, text=True, timeout=60)

    def test_refused_twice(self):
        right = hashlib.sha256(CONTENTS).hexdigest()
        Server.refuse = 2
        done = self.fetch(right)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual((self.to.read_bytes(), Server.asked), (CONTENTS, 3))
        self.assertEqual(self.fetch(right).returncode, 0)
        self.assertEqual(Server.asked, 3, 'a right file was fetched again')
        self.to.write_bytes(b'cut short')
        self.assertEqual(self.fetch(right).returncode, 0)
        self.assertEqual(self.to.read_bytes(), CONTENTS)

    def test_wrong_file(self):
        done = self.fetch('0' * 64)
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("isn't the pinned file", ' '.join(done.stderr.split()))
        self.assertFalse(self.to.exists() or Path(str(self.to) + '.partial').exists())

    def test_gone(self):
        Server.refuse = 100
        done = self.fetch('0' * 64)
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("can't download", ' '.join(done.stderr.split()))
        self.assertEqual(Server.asked, 4)


unittest.main(argv=[__file__])
