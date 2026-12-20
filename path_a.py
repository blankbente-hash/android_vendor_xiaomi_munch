#!/usr/bin/env python3
"""Stage only the two official development APEXes in the temporary vendor layer."""
from pathlib import Path
import os
from graphics.prebuilt import stage as graphics_stage
import hashlib
import io
import json
import subprocess as sp
import tempfile
import urllib.request
import xml.etree.ElementTree as ET
import zipfile
import zlib
import struct

ROOT = Path(__file__).resolve().parent
BUILD = "17174557"
TARGET = "aosp_cf_arm64_only_phone"
ARCHIVE = f"{TARGET}-target_files-{BUILD}.zip"
URL = f"https://ci.android.com/builds/submitted/{BUILD}/{TARGET}-userdebug/latest/view/{ARCHIVE}"
CACHE = ROOT / "ref/ci"
PACKAGES = {
    "keymint": ("rust_nonsecure", "46c299a20b15313c3811d93e41596e3771bde6c1e11a7597bcb5cb34e973446f"),
    "gatekeeper": ("nonsecure", "ae183854902bf565c98313058b2d4bccc3c6d46dc1f2bb14c2f6896187939ff8"),
}
WIFI_APEX_SHA256 = "5286ef44e42eacba8784e0365cbf580826f14339ae33098f3c7d6db84288d49b"


def fetch(member):
    # Fetch the selected entry using the public CI artifact and ZIP directory.
    with urllib.request.urlopen(URL, timeout=30) as r:
        url = json.loads(r.read().decode().split("var JSVariables = ")[1].split(";\n")[0])["artifactUrl"]
    if not url.startswith("https://storage.googleapis.com/android-build/"):
        raise ValueError("unexpected CI artifact URL")

    def read_range(spec):
        req = urllib.request.Request(url, headers={"Range": "bytes=" + spec})
        with urllib.request.urlopen(req, timeout=60) as r:
            if r.status != 206 or int(r.headers["Content-Length"]) > 10_000_000:
                raise ValueError("range response invalid")
            return int(r.headers["Content-Range"].split()[1].split("-")[0]), r.read()

    start, tail = read_range("-1048576")
    z = zipfile.ZipFile(io.BytesIO(tail))
    i = z.getinfo(member)
    off = start + i.header_offset
    actual, data = read_range(f"{off}-{off+i.compress_size+1023}")
    n, m = struct.unpack_from("<HH", data, 26)
    if actual != off or data[:4] != b"PK\x03\x04" or data[30:30+n].decode() != member:
        raise ValueError("bad ZIP offset")
    comp = data[30+n+m:30+n+m+i.compress_size]
    return zlib.decompress(comp, -15) if i.compress_type == 8 else comp


def verify(kind):
    variant, expected = PACKAGES[kind]
    name = f"com.android.hardware.{kind}"
    path = CACHE / f"{name}.{variant}.apex"
    if not path.is_file():
        CACHE.mkdir(parents=True, exist_ok=True)
        data = fetch("VENDOR/apex/" + path.name)
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError("wrong CI package")
        path.write_bytes(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
        raise ValueError(f"unexpected build or changed package {path}")
    apksigner = Path.home()/"Android/Sdk/build-tools/36.0.0/apksigner"
    sp.run([apksigner, "verify", "--min-sdk-version", "37", path], check=True)
    with tempfile.TemporaryDirectory() as td, zipfile.ZipFile(path) as z:
        manifest = sp.check_output(["protoc", "--decode_raw"], input=z.read("apex_manifest.pb")).decode().splitlines()
        if f'1: "{name}"' not in manifest or not {"15: 1", "16: 1"}.intersection(manifest):
            raise ValueError("not a bootstrap APEX")
        payload = Path(td)/"apex_payload.img"
        payload.write_bytes(z.read("apex_payload.img"))
        sp.run(["avbtool", "verify_image", "--image", payload], check=True)
        binary = f"/bin/hw/android.hardware.{'security.' if kind == 'keymint' else ''}{kind}-service.nonsecure"
        label = sp.check_output(["debugfs", "-R", f"ea_get -V {binary} security.selinux", payload],
                                stderr=sp.DEVNULL).strip().rstrip(b"\0").decode()
        if label != f"u:object_r:hal_{kind}_default_exec:s0":
            raise ValueError(f"unexpected HAL exec label {label}")
        elf = sp.check_output(["debugfs", "-R", "cat "+binary, payload], stderr=sp.DEVNULL)
        if not elf.startswith(b"\x7fELF\x02\x01") or elf[18:20] != b"\xb7\x00":
            raise ValueError("expected aarch64 HAL")
    print("Verified", name, BUILD)
    return path


def verify_wifi():
    name = "com.android.hardware.wifi"
    path = CACHE / f"{name}.apex"
    if not path.is_file():
        CACHE.mkdir(parents=True, exist_ok=True)
        data = fetch("VENDOR/apex/" + path.name)
        if hashlib.sha256(data).hexdigest() != WIFI_APEX_SHA256:
            raise ValueError("wrong CI Wi-Fi APEX")
        path.write_bytes(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != WIFI_APEX_SHA256:
        raise ValueError(f"unexpected build or changed package {path}")
    apksigner = Path.home()/"Android/Sdk/build-tools/36.0.0/apksigner"
    sp.run([apksigner, "verify", "--min-sdk-version", "37", path], check=True)
    with tempfile.TemporaryDirectory() as td, zipfile.ZipFile(path) as z:
        manifest = sp.check_output(["protoc", "--decode_raw"], input=z.read("apex_manifest.pb")).decode().splitlines()
        if f'1: "{name}"' not in manifest:
            raise ValueError("unexpected Wi-Fi APEX manifest")
        payload = Path(td)/"apex_payload.img"
        payload.write_bytes(z.read("apex_payload.img"))
        sp.run(["avbtool", "verify_image", "--image", payload], check=True)
        binary = "/bin/hw/android.hardware.wifi-service"
        label = sp.check_output(["debugfs", "-R", f"ea_get -V {binary} security.selinux", payload],
                                stderr=sp.DEVNULL).strip().rstrip(b"\0").decode()
        if label != "u:object_r:hal_wifi_default_exec:s0":
            raise ValueError(f"unexpected Wi-Fi HAL exec label {label}")
        elf = sp.check_output(["debugfs", "-R", "cat "+binary, payload], stderr=sp.DEVNULL)
        if not elf.startswith(b"\x7fELF\x02\x01") or elf[18:20] != b"\xb7\x00":
            raise ValueError("expected aarch64 Wi-Fi HAL")
    print("Verified", name, BUILD)
    return path


def replace_legacy(xml):
    doc = ET.fromstring(xml)
    for name in ("android.hardware.gatekeeper", "android.hardware.keymaster"):
        entries = [h for h in doc.findall("hal") if h.findtext("name") == name]
        if len(entries) != 1 or entries[0].get("format") != "hidl":
            raise ValueError("unexpected vendor manifest for " + name)
        doc.remove(entries[0])
    if any(h.findtext("name", "").startswith("android.hardware.security.") for h in doc.findall("hal")):
        raise ValueError("conflicting vendor security HAL")
    if os.environ.get("MUNCH_GRAPHICS_VENDOR") == "1":
        # No stock vendor services are imported by the graphics trial.
        # Preserve the original target level and non-HAL metadata.
        for hal in doc.findall("hal"):
            doc.remove(hal)
    # Bootstrap APEXes supply their own VINTF fragments. Do not duplicate them.
    return ET.tostring(doc, encoding="unicode") + "\n"


def layer(work):
    vendor = ROOT / "ref/live/manifest.xml"
    (work / "manifest.xml").write_text(replace_legacy(vendor.read_text()))
    cmds = ["mkdir /vendor", "ea_set /vendor security.selinux u:object_r:vendor_file:s0",
            "mkdir /vendor/apex", "ea_set /vendor/apex security.selinux u:object_r:vendor_apex_file:s0",
            f"write {work}/manifest.xml /manifest.xml",
            "ea_set /manifest.xml security.selinux u:object_r:vendor_configs_file:s0"]
    if os.environ.get("MUNCH_GRAPHICS_VENDOR") == "1":
        cmds += graphics_stage.layer_commands(work).splitlines()
        wifi_apex = verify_wifi()
        dest = "/vendor/apex/com.android.hardware.wifi.apex"
        cmds += [f"write {wifi_apex} {dest}", f"ea_set {dest} security.selinux u:object_r:vendor_apex_file:s0"]
    for kind in PACKAGES:
        path = verify(kind)
        dest = f"/vendor/apex/com.android.hardware.{kind}.apex"
        cmds += [f"write {path} {dest}", f"ea_set {dest} security.selinux u:object_r:vendor_apex_file:s0"]
    return "\n".join(cmds)+"\n"


if __name__ == "__main__":
    for kind in PACKAGES:
        verify(kind)


def network_and_policy(work):
    """Make a source-only ODM policy directory for init's normal split-policy build."""
    odm = ROOT/"ref/policy/odm/selinux"
    contexts = ROOT/"ref/live/vendor_service_contexts"
    product = ROOT/"ref/live/product-build.prop"
    text = product.read_bytes()
    override = b"ro.bpf.kver_override=5.10.239\n"
    if text.splitlines(keepends=True).count(override) != 1:
        raise ValueError("unexpected product kernel property")
    text = text.replace(override, b"")
    if os.environ.get("MUNCH_GRAPHICS_VENDOR") == "1":
        # Empty slot A has no system_other odex cache. The ROM's copy job
        # mounts postinstall, which must remain outside this RAM trial.
        if b"ro.cp_system_other_odex=" in text:
            raise ValueError("unexpected product odex configuration")
        text = text.rstrip(b"\n") + b"\nro.cp_system_other_odex=0\n"
        # Initialize Mesa inside each app rather than inheriting Zygote's EGL state.
        if b"ro.zygote.disable_gl_preload=" in text:
            raise ValueError("unexpected product graphics preload configuration")
        text += b"ro.zygote.disable_gl_preload=true\n"
    (work/"build.prop").write_bytes(text)
    service = "android.hardware.security.sharedsecret.ISharedSecret/gatekeeper"
    if service in contexts.read_text():
        raise ValueError("Gatekeeper service already declared")
    service_contexts = contexts.read_text().rstrip()+"\n"+service+" u:object_r:hal_gatekeeper_service:s0\n"
    if os.environ.get("MUNCH_GRAPHICS_VENDOR") == "1":
        service_contexts += "mapper/minigbm u:object_r:hal_graphics_mapper_service:s0\n"
    (work/"vendor_service_contexts").write_text(service_contexts)
    rules = (ROOT/"gatekeeper.cil").read_bytes()
    if os.environ.get("MUNCH_GRAPHICS_VENDOR") == "1":
        rules += b"\n" + (ROOT/"graphics/diagnostic.cil").read_bytes()
    (work/"odm_sepolicy.cil").write_bytes((odm/"odm_sepolicy.cil").read_bytes()+b"\n"+rules)
    cmds = ["mkdir /policy", "ea_set /policy security.selinux u:object_r:vendor_configs_file:s0"]
    def stage(src, dst, label):
        cmds.extend([f"write {src} {dst}", f"ea_set {dst} security.selinux u:object_r:{label}:s0"])
    for name, label in [
        ("odm_file_contexts", "file_contexts_file"),
        ("odm_hwservice_contexts", "hwservice_contexts_file"),
        ("odm_mac_permissions.xml", "mac_perms_file"),
        ("odm_property_contexts", "property_contexts_file"),
        ("odm_seapp_contexts", "seapp_contexts_file"),
        ("odm_sepolicy.cil", "sepolicy_file"),
        ("odm_service_contexts", "vendor_service_contexts_file"),
    ]:
        src = work/name if name == "odm_sepolicy.cil" else odm/name
        stage(src, "/policy/"+name, label)
    stage(product, "/original.prop", "system_file")
    stage(work/"build.prop", "/build.prop", "system_file")
    cmds.extend(["set_inode_field /build.prop mode 0100600", "set_inode_field /original.prop mode 0100600"])
    stage(contexts, "/original.contexts", "vendor_service_contexts_file")
    stage(work/"vendor_service_contexts", "/vendor_service_contexts", "vendor_service_contexts_file")
    stage(odm/"precompiled_sepolicy", "/original.policy", "sepolicy_file")
    return "\n".join(cmds)+"\n"
