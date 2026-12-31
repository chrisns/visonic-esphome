"""The board's page without a browser: signs in and signs requests as its script does."""

import hashlib
import hmac
import http.client
import json
import os


def mac(key, text):
    return hmac.new(key, text, "sha256").digest()


class Web:
    def __init__(self, port, host="127.0.0.1", timeout=20):
        self.where, self.timeout, self.n = (host, port), timeout, 0

    def raw(self, method, path, body=b"", headers=None):
        c = http.client.HTTPConnection(*self.where, timeout=self.timeout)
        try:
            c.request(method, path, body, headers or {})
            r = c.getresponse()
            return r.status, r.read()
        finally:
            c.close()

    def login(self, password, cnonce=None, nonce=None):
        hello = json.loads(self.raw("GET", "/api/hello")[1])
        nonce, cnonce = nonce or hello["nonce"], cnonce or os.urandom(16).hex()
        key = hashlib.pbkdf2_hmac("sha256", password.encode(), hello["salt"].encode(), hello["rounds"])
        proof = mac(key, f"login{nonce}{cnonce}".encode()).hex()
        self.sent = json.dumps({"nonce": nonce, "cnonce": cnonce, "proof": proof}).encode()
        status, body = self.raw("POST", "/api/login", self.sent)
        if status == 200:
            answer = json.loads(body)
            self.key, self.id, self.n = mac(key, f"session{nonce}{cnonce}".encode()), answer["session"], 0
            assert answer["proof"] == mac(self.key, b"board").hex()
        return status

    def sign(self, method, path, body=b""):
        self.n += 1
        name, _, query = path.partition("?")
        text = f"{method} {name}?{query}\n{self.n}\n".encode() + body
        return {"X-Visonic-Auth": f"{self.id}:{self.n}:{mac(self.key, text).hex()}"}

    def call(self, action, **args):
        body = json.dumps(args).encode()
        status, answer = self.raw("POST", f"/api/{action}", body, self.sign("POST", f"/api/{action}", body))
        return status, json.loads(answer or b"{}")

    def picture(self, zone):
        path = f"/api/picture?zone={zone}"
        return self.raw("GET", path, headers=self.sign("GET", path))
