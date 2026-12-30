#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""See whether the Swift package that downloads its XCFrameworks can be used before anything is published (T7-IOS-01).

    CI=true python3 tools/ios/resolve_package.py dist/ios/release

dist/ios/release is what `make_package.py --url https://localhost:8443` has made. Swift packages take binaries only over https from a server
that the system trusts. So this makes a certificate for localhost that is valid for two days, tells the system to trust it, serves the
folder, and lets `swift package resolve` download everything and compare the checksums. Because of the second step it runs only on the
machines of the CI, which are thrown away afterwards.
"""
import functools
import http.server
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading

PORT = 8443


def missing(package_swift, unpacked):
    """The XCFrameworks that Package.swift names, without those that are there."""
    wanted = {line.split('/')[-1].split(".xcframework.zip")[0] for line in package_swift.splitlines() if ".xcframework.zip" in line}
    return sorted(wanted - unpacked), wanted


def serve(folder, certificate, key):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)
    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=folder)
    server = http.server.ThreadingHTTPServer(("127.0.0.1", PORT), handler)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def main(argv):
    if len(argv) != 1 or os.environ.get("CI") != "true":
        print(__doc__, file=sys.stderr)
        return 2
    release = os.path.abspath(argv[0])
    with tempfile.TemporaryDirectory() as work:
        certificate, key = os.path.join(work, "cert.pem"), os.path.join(work, "key.pem")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=localhost", "-addext",
                        "subjectAltName=DNS:localhost", "-addext", "extendedKeyUsage=serverAuth", "-keyout", key, "-out", certificate],
                       check=True, stderr=subprocess.DEVNULL)
        subprocess.run(["sudo", "security", "authorizationdb", "write", "com.apple.trust-settings.admin", "allow"], check=True)
        subprocess.run(["sudo", "security", "add-trusted-cert", "-d", "-r", "trustRoot", "-k", "/Library/Keychains/System.keychain", certificate],
                       check=True)
        server = serve(release, certificate, key)
        # Without the zips next to it, so that they can only come from the server.
        package = os.path.join(work, "Lunivect")
        shutil.copytree(release, package, ignore=shutil.ignore_patterns("*.zip"))
        done = subprocess.run(["swift", "package", "--package-path", package, "resolve"], check=False)
        server.shutdown()
        unpacked = {folder.split(".xcframework")[0] for _, folders, _ in os.walk(os.path.join(package, ".build", "artifacts"))
                    for folder in folders if folder.endswith(".xcframework")}
        with open(os.path.join(package, "Package.swift"), encoding="utf-8") as source:
            left, wanted = missing(source.read(), unpacked)
    if done.returncode != 0 or left or not wanted:
        print(f"resolve_package.py: swift ended with {done.returncode}, not there: {', '.join(left) or 'nothing'}", file=sys.stderr)
        return 1
    print(f"resolve_package.py: {len(wanted)} XCFrameworks downloaded over https, their checksums are right")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
