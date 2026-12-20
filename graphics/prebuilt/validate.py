#!/usr/bin/env python3
"""Verify the edited vendor overlay and paired Android boot images before testing."""
from pathlib import Path
import os
import struct
import subprocess as sp
import tempfile
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[2]
IMAGE_DIR = ROOT / "images-graphics"
WORK = ROOT / "work"
RAM2 = WORK / "ram2.blocks"
BLOCKS = 128 * 1024 * 1024 // 4096
STOCK_IMAGES = ROOT / "images"


def run(args, **kwargs):
    return sp.check_output(args, stderr=sp.DEVNULL, **kwargs)


def file_from(img, path):
    data = run(["debugfs", "-R", "cat /" + path, img])
    if not data:
        raise ValueError("missing " + path)
    return data


def ea(img, path):
    return (run(["debugfs", "-R", f"ea_get -V {path} security.selinux", img])
            .decode().strip().rstrip("\x00"))


def prop(data, name):
    rows = [line for line in data.decode().splitlines()
            if line.partition("=")[0] == name]
    if len(rows) != 1:
        raise ValueError(f"expected one {name}, got {len(rows)}")
    return rows[0].partition("=")[2]


def main():
    with tempfile.TemporaryDirectory(dir=ROOT / "work") as temp:
        base = Path(temp)
        ext4 = base / "vendor-overlay.img"
        with ext4.open("wb") as f:
            f.truncate(BLOCKS * 4096)
        fd = os.open(ext4, os.O_WRONLY)
        try:
            with RAM2.open("rb") as f:
                while header := f.read(4):
                    if len(header) != 4:
                        raise ValueError("truncated overlay extent")
                    block = struct.unpack("<I", header)[0]
                    data = f.read(4096)
                    if len(data) != 4096 or block >= BLOCKS:
                        raise ValueError("invalid overlay extent")
                    os.pwrite(fd, data, block * 4096)
        finally:
            os.close(fd)
        sp.run(["e2fsck", "-fn", ext4], check=True, stdout=sp.DEVNULL, stderr=sp.DEVNULL)

        values = file_from(ext4, "vendor/build.prop")
        for name, value in [
            ("ro.hardware.egl", "mesa"),
            ("ro.hardware.vulkan", "freedreno"),
            ("ro.hardware.gralloc", "minigbm_msm"),
        ]:
            if prop(values, name) != value:
                raise ValueError(f"unexpected {name}")
        expected_labels = {
            "/vendor/build.prop": "u:object_r:vendor_configs_file:s0",
            "/vendor/etc/selinux/vendor_file_contexts": "u:object_r:file_contexts_file:s0",
            "/vendor/bin/hw/android.hardware.graphics.allocator@4.0-service.minigbm_msm":
                "u:object_r:hal_graphics_allocator_default_exec:s0",
            "/vendor/lib64/egl/libEGL_mesa.so": "u:object_r:same_process_hal_file:s0",
            "/vendor/lib64/libgallium_dri.so": "u:object_r:same_process_hal_file:s0",
            "/vendor/lib64/hw/vulkan.freedreno.so": "u:object_r:same_process_hal_file:s0",
            "/vendor/lib64/hw/gralloc.minigbm_msm.so": "u:object_r:same_process_hal_file:s0",
        }
        for path, label in expected_labels.items():
            if ea(ext4, path) != label:
                raise ValueError(f"incorrect SELinux label {path}")
        for path, forbidden in [
            ("vendor/etc/vintf/manifest/android.hardware.graphics.mapper-impl-qti-display.xml",
             {"android.hardware.graphics.mapper"}),
            ("vendor/etc/vintf/manifest/vendor.qti.hardware.display.allocator-service.xml",
             {"android.hardware.graphics.allocator"}),
            ("vendor/etc/vintf/manifest/vendor.qti.hardware.display.composer-service.xml",
             {"android.hardware.graphics.composer", "vendor.qti.hardware.display.composer"}),
        ]:
            doc = ET.fromstring(file_from(ext4, path))
            live = {hal.findtext("name") for hal in doc.findall("hal")}
            if live & forbidden:
                raise ValueError(f"legacy graphics service remains in {path}: {live & forbidden}")
        for path, hal_name, fqname in [
            ("vendor/etc/vintf/manifest/android.hardware.graphics.allocator@4.0.xml",
             "android.hardware.graphics.allocator", "@4.0::IAllocator/default"),
            ("vendor/etc/vintf/manifest/android.hardware.graphics.mapper@4.0.xml",
             "android.hardware.graphics.mapper", "@4.0::IMapper/default"),
        ]:
            doc = ET.fromstring(file_from(ext4, path))
            if not any(h.findtext("name") == hal_name and
                       any(f.text == fqname for f in h.findall("fqname"))
                       for h in doc.findall("hal")):
                raise ValueError(f"missing minigbm VINTF entry {path}")
        context_text = file_from(ext4, "vendor/etc/selinux/vendor_file_contexts").decode()
        for needle in ("hal_graphics_allocator_default_exec",
                       "EGL_mesa", "libgallium_dri", r"vulkan\.freedreno"):
            if needle not in context_text:
                raise ValueError(f"missing graphics file context {needle}")
        rc = file_from(ext4, "vendor/etc/init/android.hardware.graphics.allocator@4.0-service.minigbm_msm.rc").decode()
        if "service vendor.graphics.allocator-4-0 " not in rc:
            raise ValueError("minigbm allocator init service missing")
        apex_path = IMAGE_DIR / "composer.apex"
        if not apex_path.is_file():
            raise ValueError("saved composer APEX is missing")

        for directory in (STOCK_IMAGES, IMAGE_DIR):
            sp.run(["sha256sum", "-c", "trial.sha256"], cwd=directory, check=True,
                   stdout=sp.DEVNULL)
        unpack = base / "unpack"
        unpack.mkdir()
        for name in ("boot.img", "vendor_boot.img"):
            info = run(["unpack_bootimg", "--boot_img", str(IMAGE_DIR/name),
                        "--out", str(unpack/name)], text=True)
            if "header version: 3" not in info:
                raise ValueError(f"{name} is not boot header v3")
        if not (unpack/"vendor_boot.img/vendor_ramdisk").is_file():
            raise ValueError("vendor ramdisk is missing")
    print("PASS stock diagnostic image hashes")
    print("PASS Android boot image v3 pair and graphics overlay checksum")
    print("PASS Mesa, Freedreno, minigbm properties and ELF labels")
    print("PASS minigbm VINTF entries and removal of conflicting QTI HALs")
    print("PASS temporary vendor APEX and SELinux file contexts")


if __name__ == "__main__":
    main()
