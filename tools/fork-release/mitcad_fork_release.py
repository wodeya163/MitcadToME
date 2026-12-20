#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
mitcad_fork_release.py — self-hosted release tooling for the MitcadToME fork.

This mirrors the upstream Rust `mitcad-release` (core/update/src/bin/mitcad-release.rs)
so the fork can sign its own `update-manifest.json` and publish installer assets to
GitHub Releases, without rebuilding the whole C++/Qt/OCCT application here.

Signing scheme (must stay byte-compatible with the built-in verifier):
  - Private release key: 32-byte Ed25519 seed, stored as 64 lowercase hex digits.
  - Public key: 32-byte verifying key, 64 lowercase hex digits, built into the app
    via packaging/update-key.txt.
  - Manifest message: b"mitcad-update-manifest\n" + the exact bytes of the inner
    manifest JSON as written in the `manifest` field of the envelope.
  - File statement:
      mitcad-update-file\n
      version <version>\n
      platform <platform>\n
      size <size>\n
      sha256 <sha256>\n
  - Manifest / file signatures are plain Ed25519 (not Ed25519ph), lowercase hex.

Subcommands:
  genkey [--key-file PATH]          Generate a new release key, write the private
                                    seed to PATH (default: mitcad-fork-release.key),
                                    print the public key.
  public-key --key-file PATH        Print the public key hex for the private seed.
  manifest --version V --notes URL
           --asset PLATFORM FILE URL ... [--date YYYY-MM-DD] [--expires YYYY-MM-DD]
           --out FILE               Sign one installer per platform and write the
                                    signed update-manifest.json.
  verify --manifest FILE --key PUBLIC-HEX [--asset PLATFORM FILE] ...
                                    Verify the manifest signature and download files.
  renew --manifest FILE --key-file PATH --out FILE [--expires YYYY-MM-DD]
                                    Re-sign the latest manifest with a new expiry.
  upload --repo OWNER/NAME --tag vX.Y.Z --manifest FILE
           [--asset FILE [--asset-name NAME]] ...
                                    Create (or reuse) the GitHub release and upload the
                                    manifest and installer assets. The private seed is
                                    read from --key-file or MITCAD_RELEASE_KEY_FILE;
                                    the GitHub token from MITCAD_GITHUB_TOKEN, else the
                                    Git Credential Manager.

The private key MUST stay secret: never commit it to the repository.
"""

import base64
import datetime
import hashlib
import json
import os
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request

try:
    from nacl.signing import SigningKey
except ImportError:  # pragma: no cover
    sys.stderr.write("pynacl is required: pip install pynacl\n")
    raise

MANIFEST_FORMAT = 1
MANIFEST_VALIDITY_DAYS = 90
MANIFEST_CONTEXT = b"mitcad-update-manifest\n"
FILE_CONTEXT = "mitcad-update-file"
BROWSER_CONTEXT = "mitcad-browser-package"
DEFAULT_REPO = "wodeya163/MitcadToME"


# ---------------------------------------------------------------------------
# Keys
# ---------------------------------------------------------------------------

def _seed_from_text(text: str) -> bytes:
    seed = bytes.fromhex(text.strip())
    if len(seed) != 32:
        raise SystemExit("private release key must be 32 bytes (64 hex digits)")
    return seed


def signing_key(key_file: str = "", key_text: str = "") -> SigningKey:
    if not key_text:
        if not key_file:
            key_file = os.environ.get("MITCAD_RELEASE_KEY_FILE", "")
        if not key_file:
            raise SystemExit("no release key: pass --key-file or set MITCAD_RELEASE_KEY_FILE")
        with open(key_file, "r", encoding="utf-8") as f:
            key_text = f.read()
    return SigningKey(_seed_from_text(key_text))


def public_hex(key: SigningKey) -> str:
    return key.verify_key.encode().hex()


def genkey(key_file: str) -> str:
    seed = os.urandom(32)
    sk = SigningKey(seed)
    with open(key_file, "w", encoding="utf-8", newline="\n") as f:
        f.write(seed.hex() + "\n")
    try:
        os.chmod(key_file, 0o600)
    except OSError:
        pass
    return public_hex(sk)


# ---------------------------------------------------------------------------
# Digests and statements
# ---------------------------------------------------------------------------

def digest_file(path: str):
    h = hashlib.sha256()
    size = 0
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
            size += len(chunk)
    return size, h.hexdigest()


def file_statement(version: str, platform: str, size: int, sha256: str) -> str:
    return f"{FILE_CONTEXT}\nversion {version}\nplatform {platform}\nsize {size}\nsha256 {sha256}\n"


def sign_file(version: str, platform: str, path: str, url: str, key: SigningKey) -> dict:
    size, sha256 = digest_file(path)
    signature = key.sign(file_statement(version, platform, size, sha256).encode()).signature.hex()
    return {"url": url, "size": size, "sha256": sha256, "signature": signature}


# ---------------------------------------------------------------------------
# Manifest JSON (mirrors the Rust struct field order; assets sorted by platform)
# ---------------------------------------------------------------------------

def _dump_inner(manifest: dict) -> str:
    # serde_json::to_string_pretty: 2-space indent, UTF-8, assets in BTreeMap order.
    return json.dumps(manifest, indent=2, ensure_ascii=False)


def build_inner(version: str, date: str, expires: str, notes: str,
                assets: dict, browser: list) -> dict:
    inner = {
        "format": MANIFEST_FORMAT,
        "version": version,
        "date": date,
        "notes": notes,
        "assets": {p: assets[p] for p in sorted(assets)},
    }
    if expires:
        inner["expires"] = expires
    if browser:
        inner["browser"] = browser
    return inner


def sign_manifest(inner: dict, key: SigningKey) -> str:
    text = _dump_inner(inner)
    message = MANIFEST_CONTEXT + text.encode("utf-8")
    signature = key.sign(message).signature.hex()
    return '{{\n"manifest": {},\n"signature": "{}"\n}}\n'.format(text, signature)


def _extract_raw_manifest(text: str) -> str:
    """Pull the raw substring of the `manifest` field from an envelope, like the
    Rust RawValue does, so verification signs over the exact written bytes."""
    decoder = json.JSONDecoder()
    obj, end = decoder.raw_decode(text)
    # Re-walk to locate the manifest raw span.
    idx = text.index('"manifest"')
    colon = text.index(":", idx) + 1
    start = text.index("{", colon)
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise SystemExit("cannot locate manifest object in envelope")


def verify_manifest(text: str, public_keys: list, assets: list):
    obj = json.loads(text)
    raw = _extract_raw_manifest(text)
    message = MANIFEST_CONTEXT + raw.encode("utf-8")
    manifest = json.loads(raw)
    from nacl.exceptions import BadSignatureError
    from nacl.signing import VerifyKey
    verified = False
    for pub in public_keys:
        vk = VerifyKey(bytes.fromhex(pub))
        try:
            vk.verify(message, bytes.fromhex(obj["signature"]))
            verified = True
            break
        except BadSignatureError:
            continue
    if not verified:
        raise SystemExit("manifest signature does not match any trusted release key")
    if manifest["format"] != MANIFEST_FORMAT:
        raise SystemExit(f"manifest format {manifest['format']} is not {MANIFEST_FORMAT}")
    for platform, path in assets:
        asset = manifest["assets"].get(platform)
        if not asset:
            raise SystemExit(f"manifest has no download for {platform}")
        size, sha256 = digest_file(path)
        if size != asset["size"]:
            raise SystemExit(f"{platform}: {size} bytes instead of {asset['size']}")
        if sha256 != asset["sha256"]:
            raise SystemExit(f"{platform}: SHA-256 differs from the manifest")
        stmt = file_statement(manifest["version"], platform, size, asset["sha256"]).encode()
        ok = False
        for pub in public_keys:
            vk = VerifyKey(bytes.fromhex(pub))
            try:
                vk.verify(stmt, bytes.fromhex(asset["signature"]))
                ok = True
                break
            except BadSignatureError:
                continue
        if not ok:
            raise SystemExit(f"{platform}: file signature does not match the release key")
    return manifest


# ---------------------------------------------------------------------------
# GitHub upload
# ---------------------------------------------------------------------------

def _github_token() -> str:
    tok = os.environ.get("MITCAD_GITHUB_TOKEN", "").strip()
    if tok:
        return tok
    p = subprocess.run(["git", "credential", "fill"],
                        input="protocol=https\nhost=github.com\n\n",
                        capture_output=True, text=True, timeout=30)
    kv = dict(l.split("=", 1) for l in p.stdout.strip().splitlines() if "=" in l)
    return kv.get("password", "")


def _api(method: str, url: str, token: str, body=None, raw=None, content_type=None):
    headers = {"Authorization": "Bearer " + token, "User-Agent": "mitcad-fork-release/1.0",
               "Accept": "application/vnd.github+json"}
    data = None
    if raw is not None:
        data = raw
        headers["Content-Type"] = content_type or "application/octet-stream"
    elif body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=3600) as resp:
        payload = resp.read()
        return resp.status, json.loads(payload.decode() or "null")


def upload_release(repo: str, tag: str, manifest_path: str, assets: list,
                   prerelease: bool = False):
    token = _github_token()
    if not token:
        raise SystemExit("no GitHub token: set MITCAD_GITHUB_TOKEN or sign in to git credential")
    # Published releases are immutable. A retry must use the same draft: an
    # existing release or asset is never overwritten.
    rel = None
    try:
        st, rel = _api("GET", f"https://api.github.com/repos/{repo}/releases/tags/{tag}", token)
    except urllib.error.HTTPError as exc:
        if exc.code != 404:
            raise
    if rel is not None:
        raise SystemExit(f"release {tag} already exists; increment the patch version")
    st, rel = _api("POST", f"https://api.github.com/repos/{repo}/releases", token,
                   body={"tag_name": tag, "name": tag, "target_commitish": "main",
                         "draft": True, "prerelease": prerelease,
                         "body": "MitcadToME fork release."})
    release_id = rel["id"]
    existing = {a["name"]: a["url"] for a in rel.get("assets", [])}

    def push(local: str, name: str):
        if name in existing:
            raise SystemExit(f"asset {name} already exists in {tag}; assets are immutable")
        enc = urllib.parse.quote(name)
        url = f"https://uploads.github.com/repos/{repo}/releases/{release_id}/assets?name={enc}"
        with open(local, "rb") as f:
            raw = f.read()
        st, asset = _api("POST", url, token, raw=raw,
                         content_type="application/octet-stream")
        print(f"uploaded {name}: {asset['browser_download_url']}")

    push(manifest_path, "update-manifest.json")
    for local, name in assets:
        push(local, name)
    _api("PATCH", f"https://api.github.com/repos/{repo}/releases/{release_id}", token,
         body={"draft": False, "make_latest": "true"})
    print(f"release page: https://github.com/{repo}/releases/tag/{tag}")


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _take(args, name, count=1, required=False):
    out, i = [], 0
    while i < len(args):
        if args[i] == name:
            vals = args[i + 1:i + 1 + count]
            if len(vals) < count:
                raise SystemExit(f"{name} needs {count} value(s)")
            out.append(vals)
            i += 1 + count
        else:
            i += 1
    if required and not out:
        raise SystemExit(f"{name} is required")
    return out


def main(argv):
    if not argv:
        print(__doc__)
        return 0
    cmd, args = argv[0], argv[1:]

    if cmd == "genkey":
        kf = next((v[0] for v in _take(args, "--key-file", 1)), "mitcad-fork-release.key")
        pub = genkey(kf)
        print(f"private seed written: {kf}")
        print(f"public key: {pub}")
        return 0

    if cmd == "public-key":
        kf = _take(args, "--key-file", 1, required=True)[0][0]
        print(public_hex(signing_key(key_file=kf)))
        return 0

    if cmd == "manifest":
        version = _take(args, "--version", 1, required=True)[0][0]
        notes = _take(args, "--notes", 1, required=True)[0][0]
        out = _take(args, "--out", 1, required=True)[0][0]
        date = next((v[0] for v in _take(args, "--date", 1)),
                    datetime.datetime.now(datetime.timezone.utc).date().isoformat())
        expires = next((v[0] for v in _take(args, "--expires", 1)),
                        (datetime.datetime.now(datetime.timezone.utc).date()
                         + datetime.timedelta(days=MANIFEST_VALIDITY_DAYS)).isoformat())
        key = signing_key(key_file=os.environ.get("MITCAD_RELEASE_KEY_FILE", ""))
        assets = {}
        for platform, file, url in _take(args, "--asset", 3):
            assets[platform] = sign_file(version, platform, file, url, key)
            print(f"{platform}: {file} ({assets[platform]['size']} bytes, "
                  f"SHA-256 {assets[platform]['sha256']})")
        inner = build_inner(version, date, expires, notes, assets, [])
        with open(out, "w", encoding="utf-8", newline="\n") as f:
            f.write(sign_manifest(inner, key))
        print(f"{out}: MitCad {version} signed, expires {expires}")
        return 0

    if cmd == "verify":
        manifest = _take(args, "--manifest", 1, required=True)[0][0]
        pub = _take(args, "--key", 1, required=True)[0][0]
        assets = [(p, f) for p, f in _take(args, "--asset", 2)]
        with open(manifest, "r", encoding="utf-8") as f:
            text = f.read()
        m = verify_manifest(text, [pub], assets)
        print(f"{manifest}: MitCad {m['version']} of {m['date']}, "
              f"expires {m.get('expires', 'never')}, signature good")
        return 0

    if cmd == "renew":
        manifest = _take(args, "--manifest", 1, required=True)[0][0]
        out = _take(args, "--out", 1, required=True)[0][0]
        expires = next((v[0] for v in _take(args, "--expires", 1)),
                       (datetime.datetime.now(datetime.timezone.utc).date()
                        + datetime.timedelta(days=MANIFEST_VALIDITY_DAYS)).isoformat())
        key = signing_key(key_file=os.environ.get("MITCAD_RELEASE_KEY_FILE", ""))
        with open(manifest, "r", encoding="utf-8") as f:
            text = f.read()
        m = verify_manifest(text, [public_hex(key)], [])
        inner = build_inner(m["version"], m["date"], expires, m["notes"], m["assets"],
                            m.get("browser", []))
        with open(out, "w", encoding="utf-8", newline="\n") as f:
            f.write(sign_manifest(inner, key))
        print(f"{out}: renewed, expires {expires}")
        return 0

    if cmd == "upload":
        repo = next((v[0] for v in _take(args, "--repo", 1)), DEFAULT_REPO)
        tag = _take(args, "--tag", 1, required=True)[0][0]
        manifest = _take(args, "--manifest", 1, required=True)[0][0]
        asset_pairs = []
        for a in _take(args, "--asset", 2):
            local = a[0]
            name = a[1] if len(a) > 1 else os.path.basename(local)
            asset_pairs.append((local, name))
        part_dirs = _take(args, "--part-dir", 1)
        if part_dirs:
            directory = part_dirs[0][0]
            part_files = sorted(
                os.path.join(directory, entry)
                for entry in os.listdir(directory)
                if entry == "parts.json" or ".part" in entry
            )
            if not part_files:
                raise SystemExit(f"no installer parts in {directory}")
            asset_pairs.extend((path, os.path.basename(path)) for path in part_files)
        prerelease = any(x == "--prerelease" for x in args)
        upload_release(repo, tag, manifest, asset_pairs, prerelease=prerelease)
        return 0

    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
