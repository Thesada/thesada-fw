import hashlib, json, re, os

try:
    Import("env")
except NameError:
    env = None

# Signed-bytes encoding for a manifest signature. Must match otaSigEncode in
# lib/thesada-core/src/ota_sig_policy.h byte for byte (shared vector in tests/).
SIG_DOMAIN = b"thesada-ota-manifest-v1\x00"
SIG_FIELD_MAX = 64
SIG_SIZE_MAX = 0xFFFFFFFF
_SIG_FIELD_RE = re.compile(r"[A-Za-z0-9._-]+")
_SIG_VERSION_RE = re.compile(r"([0-9]+)\.([0-9]+)\.([0-9]+)")
_SIG_SHA_RE = re.compile(r"[0-9A-Fa-f]{64}")
_SIG_INT_MAX = 0x7FFFFFFF


def encode_signed_bytes(alg, key_id, target, version, size, sha256):
    """Bytes a manifest signature covers: domain tag, then alg, key_id, target
    and version each as a one-byte length and ASCII, size as u32 big-endian and
    sha256 as 32 raw bytes. url is left out so a mirror can rewrite it.

    in:  the manifest fields. out: bytes. Raises ValueError on a field the
    device encoder would refuse.
    """
    out = bytearray(SIG_DOMAIN)
    for name, value in (("alg", alg), ("key_id", key_id), ("target", target),
                        ("version", version)):
        if not isinstance(value, str) or not value:
            raise ValueError(f"{name} missing")
        if len(value) > SIG_FIELD_MAX or not _SIG_FIELD_RE.fullmatch(value):
            raise ValueError(f"{name} malformed")
        out.append(len(value))
        out += value.encode("ascii")
    m = _SIG_VERSION_RE.fullmatch(version)
    if not m or any(int(g) > _SIG_INT_MAX for g in m.groups()):
        raise ValueError("version malformed")
    if isinstance(size, bool) or not isinstance(size, int) or not 0 < size <= SIG_SIZE_MAX:
        raise ValueError("size out of range")
    out += size.to_bytes(4, "big")
    if not isinstance(sha256, str) or not _SIG_SHA_RE.fullmatch(sha256):
        raise ValueError("sha256 malformed")
    out += bytes.fromhex(sha256)
    return bytes(out)


def write_manifest(bin_path, manifest_path, config_h, target):
    """Write the manifest nodes fetch to check for updates.

    in:  the firmware binary, the manifest path to write, the config header
    that carries FIRMWARE_VERSION, the env name a signature names as target.
    out: none, writes manifest_path. Raises ValueError on a bad target.
    """
    if not isinstance(target, str) or len(target) > SIG_FIELD_MAX \
            or not _SIG_FIELD_RE.fullmatch(target):
        raise ValueError(f"target malformed: {target!r}")

    # Read version from config.h
    version = "0.0.0"
    if os.path.exists(config_h):
        with open(config_h, "r") as f:
            for line in f:
                match = re.search(r'#define\s+FIRMWARE_VERSION\s+"([^"]+)"', line)
                if match:
                    version = match.group(1)
                    break

    # Compute SHA256
    sha256 = hashlib.sha256()
    with open(bin_path, "rb") as f:
        for chunk in iter(lambda: f.read(8192), b""):
            sha256.update(chunk)
    digest = sha256.hexdigest()

    # Get binary size
    bin_size = os.path.getsize(bin_path)

    # Write manifest
    # "url" points to the specific release asset for this version so the
    # SHA256 check matches exactly. The manifest itself is published as the
    # "latest/download" permalink so devices always fetch the newest manifest.
    GITHUB_REPO = "Thesada/thesada-fw"
    # CalVer release tags carry no v-prefix (ci.yml creates "26.07.1"), and
    # GitHub asset URLs require an exact tag match.
    url = f"https://github.com/{GITHUB_REPO}/releases/download/{version}/firmware.bin"
    manifest = {
        "version": version,
        "url": url,
        "sha256": digest,
        "size": bin_size,
        "target": target,
    }

    os.makedirs(os.path.dirname(manifest_path) or ".", exist_ok=True)
    with open(manifest_path, "w") as f:
        json.dump(manifest, f, indent=2)

    print(f"Manifest: {manifest_path}")
    print(f"  version: {version}")
    print(f"  sha256:  {digest}")
    print(f"  size:    {bin_size} bytes")
    print(f"  target:  {target}")

def generate_manifest(source, target, env):
    """SCons post action: build/firmware.json from build/firmware.bin."""
    project_dir = env.subst("$PROJECT_DIR")
    bin_path = os.path.join(project_dir, "build", "firmware.bin")
    if not os.path.exists(bin_path):
        print("WARNING: build/firmware.bin not found - skipping manifest generation")
        return
    write_manifest(bin_path, os.path.join(project_dir, "build", "firmware.json"),
                   os.path.join(project_dir, "src", "thesada_config.h"), env["PIOENV"])


if env is not None:
    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", generate_manifest)
elif __name__ == "__main__":
    # make dist: SCons skips post actions on an unchanged bin, so dist writes its own.
    import sys
    if len(sys.argv) != 4:
        sys.exit("usage: generate_manifest.py FIRMWARE.bin MANIFEST.json TARGET_ENV")
    try:
        write_manifest(sys.argv[1], sys.argv[2],
                       os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                    "src", "thesada_config.h"), sys.argv[3])
    except ValueError as e:
        sys.exit(f"generate_manifest.py: {e}")
