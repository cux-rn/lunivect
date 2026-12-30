#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""See whether the Swift package that downloads its XCFrameworks can be used before anything is published (T7-IOS-01).

    python3 tools/ios/resolve_package.py dist/ios/release

dist/ios/release is what `make_package.py --url https://...` has made: Package.swift with an address and a checksum for each XCFramework,
and the zips. Nothing has to be on that server, and nothing is changed on the computer:

1. Swift reads Package.swift as it is;
2. there is exactly one zip for each address, and `swift package compute-checksum` says of it what Package.swift says;
3. with the zips from the folder instead of the addresses, `swift package resolve` unpacks all of them.

The download itself is not tried: Swift takes it only over https from a server that the system trusts.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

TARGET = re.compile(r'\.binaryTarget\(name: "(\w+)", url: "https://[^"]+/([^"/]+\.zip)", checksum: "([0-9a-f]{64})"\)')


def downloads(package_swift):
    """{file name: (name of the target, checksum)}"""
    return {file: (name, checksum) for name, file, checksum in TARGET.findall(package_swift)}


def from_folder(package_swift):
    """The same package, with the zips next to it instead of on a server."""
    return TARGET.sub(r'.binaryTarget(name: "\1", path: "\2")', package_swift)


def problems(package_swift, zips, checksum_of):
    """`zips` are the names of the files that are there."""
    wanted = downloads(package_swift)
    out = [] if wanted else ["Package.swift downloads nothing"]
    out += [f"{name} is not there" for name in sorted(set(wanted) - set(zips))]
    out += [f"{name} is not in Package.swift" for name in sorted(set(zips) - set(wanted))]
    out += [f"{name} has another checksum than Package.swift says" for name in sorted(set(zips) & set(wanted))
            if checksum_of(name) != wanted[name][1]]
    return out


def swift(*args):
    done = subprocess.run(["swift", "package", *args], stdout=subprocess.PIPE, encoding="utf-8", check=False)
    if done.returncode != 0:
        raise SystemExit(f"resolve_package.py: swift package {' '.join(args)}: {done.returncode}\n{done.stdout}")
    return done.stdout


def unpacked(package):
    return {folder[:-len(".xcframework")] for _, folders, _ in os.walk(os.path.join(package, ".build", "artifacts"))
            for folder in folders if folder.endswith(".xcframework")}


def main(argv):
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    release = os.path.abspath(argv[0])
    with open(os.path.join(release, "Package.swift"), encoding="utf-8") as source:
        package_swift = source.read()
    zips = [name for name in os.listdir(release) if name.endswith(".zip")]
    wrong = problems(package_swift, zips, lambda name: swift("compute-checksum", os.path.join(release, name)).strip())
    names = {name for name, _ in downloads(package_swift).values()}
    with tempfile.TemporaryDirectory() as work:
        package = os.path.join(work, "Lunivect")
        shutil.copytree(release, package)
        read = json.loads(swift("--package-path", package, "dump-package"))
        seen = {target["name"] for target in read["targets"] if target["type"] == "binary" and target.get("url")}
        wrong += [f"{name}: Swift reads something else than this script" for name in sorted(seen ^ names)]
        if not wrong:
            with open(os.path.join(package, "Package.swift"), "w", encoding="utf-8", newline="\n") as target:
                target.write(from_folder(package_swift))
            swift("--package-path", package, "resolve")
            wrong += [f"{name} has not been unpacked" for name in sorted(names - unpacked(package))]
    for line in wrong:
        print(f"resolve_package.py: {line}", file=sys.stderr)
    if not wrong:
        print(f"resolve_package.py: Swift reads the addresses of {len(names)} XCFrameworks, their checksums are right, and it unpacks them")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
