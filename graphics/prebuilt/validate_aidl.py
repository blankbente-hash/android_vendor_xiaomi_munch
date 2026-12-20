#!/usr/bin/env python3
"""Check the Android 17 AIDL graphics vendor layer and boot image pair."""
import argparse
from pathlib import Path
import gzip
import os
import re
import stage
import struct
import subprocess as sp
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "work"
BLOCKS = 128 * 1024 * 1024 // 4096


def run(args, **kwargs):
    return sp.check_output(args, stderr=sp.DEVNULL, **kwargs)


def file_from(img, path):
    data = run(["debugfs", "-R", "cat /" + path, img])
    if not data:
        raise ValueError("missing " + path)
    return data


def label(img, path):
    return (run(["debugfs", "-R", f"ea_get -V {path} security.selinux", img])
            .decode().strip().rstrip("\x00"))


def property_value(data, name):
    rows = [line for line in data.decode().splitlines()
            if line.partition("=")[0] == name]
    if len(rows) != 1:
        raise ValueError(f"expected one {name}, got {len(rows)}")
    return rows[0].partition("=")[2]


def check_manifest(img, path, fmt, name, version, instance):
    doc = ET.fromstring(file_from(img, path))
    for hal in doc.findall("hal"):
        if (hal.get("format") == fmt and hal.findtext("name") == name
                and (version is None or hal.findtext("version") == version)
                and any(f.text == instance for f in hal.findall("fqname"))):
            return
    raise ValueError(f"missing {fmt} HAL {name} {instance} in {path}")


def main(panel=None):
    baseline = ROOT / ("images-graphics-aidl-v29" if panel else "images-graphics-aidl-v44")
    image_dir = ROOT / f"images-graphics-aidl-v{panel}" if panel else baseline
    with tempfile.TemporaryDirectory(dir=WORK) as temp:
        base = Path(temp)
        sp.run(["sha256sum", "-c", "trial.sha256"], cwd=image_dir, check=True,
               stdout=sp.DEVNULL)
        unpack = base / "unpack"
        unpack.mkdir()
        for name in ("boot.img", "vendor_boot.img", "vendor_boot-untimed.img"):
            info = run(["unpack_bootimg", "--boot_img", str(image_dir/name),
                        "--out", str(unpack/name)], text=True)
            if "header version: 3" not in info:
                raise ValueError(f"{name} is not boot header v3")
            if name.startswith("vendor_boot"):
                args = next(line for line in info.splitlines() if line.startswith("vendor command line args:"))
                expected = "0" if name == "vendor_boot-untimed.img" else "300"
                if [v for v in args.split() if v.startswith("munch_trial.")] != [
                        "munch_trial.timeout_sec=" + expected]:
                    raise ValueError(f"unexpected timer configuration in {name}")
                if "androidboot.selinux=enforcing" not in args.split():
                    raise ValueError("missing enforcing mode")
        with gzip.open(unpack/"boot.img/kernel", "rb") as kernel:
            image = kernel.read()
            if b"munch_trial.timeout_sec\0" not in image:
                raise ValueError("kernel lacks the configurable munch trial timer")
            if b"l11r panel dimming enabled" not in image:
                raise ValueError("missing l11r dimming driver")
            if (b"munch DSI idle brightness path" in image) != (panel != 30):
                raise ValueError("unexpected DSI brightness path for this image")
        if panel:
            if (unpack/"boot.img/kernel").read_bytes() != (image_dir/"kernel/Image.gz").read_bytes():
                raise ValueError("incorrect panel kernel")
            run(["unpack_bootimg", "--boot_img", baseline/"boot.img", "--out", unpack/"baseline"])
            if (unpack/"boot.img/ramdisk").read_bytes() != (unpack/"baseline/ramdisk").read_bytes():
                raise ValueError("first boot ramdisk changed")
            for name in ("vendor_boot.img", "vendor_boot-untimed.img"):
                if (baseline/name).read_bytes() != (image_dir/name).read_bytes():
                    raise ValueError("panel trial must preserve the V29 vendor images")
        del image
        # The boot header has a fixed-length, NUL-padded command line.
        timed = (image_dir/"vendor_boot.img").read_bytes()
        key = b"munch_trial.timeout_sec=300"
        if timed.count(key) != 1 or timed.replace(key, b"munch_trial.timeout_sec=0\0\0") != (
                image_dir/"vendor_boot-untimed.img").read_bytes():
            raise ValueError("untimed vendor_boot differs beyond its timeout field")
        if not (unpack / "vendor_boot.img/vendor_ramdisk").is_file():
            raise ValueError("vendor ramdisk is missing")

        # Use the exact bootloader payload instead of mutable host staging files.
        data_blocks = base / "ram0.blocks"
        with gzip.open(unpack/"vendor_boot.img/vendor_ramdisk", "rb") as archive:
            with data_blocks.open("wb") as output:
                sp.run(["cpio", "-i", "--quiet", "--to-stdout", "ram0.blocks"],
                       input=archive.read(), stdout=output, check=True)
        data_image = base / "ram0.ext4"
        with data_image.open("wb") as f:
            f.truncate(2048 * 1024 * 1024)
        fd = os.open(data_image, os.O_WRONLY)
        try:
            with data_blocks.open("rb") as f:
                while header := f.read(4):
                    if len(header) != 4:
                        raise ValueError("truncated RAM data extent")
                    block = struct.unpack("<I", header)[0]
                    data = f.read(4096)
                    if len(data) != 4096 or block >= 2048 * 1024 // 4:
                        raise ValueError("invalid RAM data extent")
                    os.pwrite(fd, data, block * 4096)
        finally:
            os.close(fd)
        sp.run(["e2fsck", "-fn", data_image], check=True,
               stdout=sp.DEVNULL, stderr=sp.DEVNULL)
        settings = ET.fromstring(run(
            ["debugfs", "-R", "cat /system/users/0/settings_global.xml", data_image]))
        expected_settings = [
            {"id": "1", "name": "fstrim_mandatory_interval", "value": "0", "package": "android"},
        ]
        if not panel:
            expected_settings.append(
                {"id": "2", "name": "stay_on_while_plugged_in", "value": "2", "package": "android"})
        if (settings.tag != "settings" or settings.get("version") != "121"
                or [child.attrib for child in settings] != expected_settings):
            raise ValueError("invalid seeded RAM-only global settings")
        if label(data_image, "/system/users/0/settings_global.xml") != "u:object_r:system_data_file:s0":
            raise ValueError("incorrect RAM-only settings file label")
        stat = run(["debugfs", "-R", "stat /system/users/0/settings_global.xml", data_image],
                   text=True)
        if not re.search(r"Type: regular\s+Mode:\s+0600\b", stat):
            raise ValueError("RAM-only settings file must be mode 0600")

        blocks = base / "ram2.blocks"
        with gzip.open(unpack/"vendor_boot.img/vendor_ramdisk", "rb") as archive:
            with blocks.open("wb") as output:
                sp.run(["cpio", "-i", "--quiet", "--to-stdout", "ram2.blocks"],
                       input=archive.read(), stdout=output, check=True)
        ext4 = base / "vendor-overlay.img"
        with ext4.open("wb") as f:
            f.truncate(BLOCKS * 4096)
        fd = os.open(ext4, os.O_WRONLY)
        try:
            with blocks.open("rb") as f:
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
        sp.run(["e2fsck", "-fn", ext4], check=True,
               stdout=sp.DEVNULL, stderr=sp.DEVNULL)

        props = file_from(ext4, "vendor/build.prop")
        expected_props = [("ro.hardware.egl", "mesa"),
                          ("ro.hardware.vulkan", "freedreno"),
                          ("ro.hardware.gralloc", "minigbm"),
                          ("ro.hardware.audio.primary", "default")]
        if not panel:
            expected_props += [("ro.hardware.camera", "munch"),
                               ("wifi.interface", "wlan0"),
                               ("ro.bluetooth.a2dp_offload.supported", "false"),
                               ("persist.bluetooth.a2dp_offload.disabled", "true")]
        for name, value in expected_props:
            if property_value(props, name) != value:
                raise ValueError(f"unexpected {name}")

        labels = {
            "/vendor/bin/hw/android.hardware.graphics.allocator-service.minigbm":
                "u:object_r:hal_graphics_allocator_default_exec:s0",
            "/vendor/etc/selinux/vendor_file_contexts":
                "u:object_r:file_contexts_file:s0",
            "/vendor/etc/ueventd.rc": "u:object_r:vendor_configs_file:s0",
            "/vendor/lib64/hw/mapper.minigbm.so":
                "u:object_r:same_process_hal_file:s0",
            "/vendor/lib64/libminigbm_gralloc.so":
                "u:object_r:same_process_hal_file:s0",
            "/vendor/lib64/libminigbm_gralloc_msm.so":
                "u:object_r:same_process_hal_file:s0",
            "/vendor/lib64/libui.so":
                "u:object_r:same_process_hal_file:s0",
        }
        for path, expected in labels.items():
            if label(ext4, path) != expected:
                raise ValueError(f"incorrect SELinux label {path}")

        base_manifest = ET.fromstring(file_from(ext4, "manifest.xml"))
        if base_manifest.findall("hal") or base_manifest.findtext("sepolicy/version") != "202604":
            raise ValueError("unexpected stock HAL or incorrect trial sepolicy version")
        fragments = run(["debugfs", "-R", "ls -p /vendor/etc/vintf/manifest", ext4]).decode()
        advertised = []
        for name in re.findall(r"/([^/\n]+\.xml)/", fragments):
            doc = ET.fromstring(file_from(ext4, "vendor/etc/vintf/manifest/" + name))
            advertised.extend(h.findtext("name") for h in doc.findall("hal"))
        expected_hals = ["android.hardware.audio", "android.hardware.audio.effect",
                         "android.hardware.graphics.allocator",
                         "android.hardware.graphics.composer3", "android.hardware.health", "mapper"]
        if not panel:
            expected_hals = sorted(expected_hals + [
                "android.hardware.bluetooth",
                "android.hardware.camera.provider",
                "android.hardware.wifi.supplicant",
                "vendor.qti.hardware.wifi.supplicant",
            ])
        if sorted(advertised) != expected_hals:
            raise ValueError(f"unexpected trial HAL fragments: {advertised}")
        check_manifest(ext4, "vendor/etc/vintf/manifest/allocator.minigbm.xml",
                       "aidl", "android.hardware.graphics.allocator", "3",
                       "IAllocator/default")
        check_manifest(ext4, "vendor/etc/vintf/manifest/mapper.minigbm.xml",
                       "native", "mapper", None, "@5.0/minigbm")
        rc = file_from(ext4, "vendor/etc/init/android.hardware.graphics.allocator-service.minigbm.rc").decode()
        if ("service vendor.graphics.allocator /vendor/bin/hw/" not in rc
                or "/apex/com.google.cf.gralloc/" in rc):
            raise ValueError("allocator init service does not use the vendor binary")

        forbidden = {
            "vendor/etc/vintf/manifest/android.hardware.graphics.mapper-impl-qti-display.xml":
                {"android.hardware.graphics.mapper"},
            "vendor/etc/vintf/manifest/vendor.qti.hardware.display.allocator-service.xml":
                {"android.hardware.graphics.allocator"},
            "vendor/etc/vintf/manifest/vendor.qti.hardware.display.composer-service.xml":
                {"android.hardware.graphics.composer", "vendor.qti.hardware.display.composer"},
        }
        for path, names in forbidden.items():
            doc = ET.fromstring(file_from(ext4, path))
            current = {hal.findtext("name") for hal in doc.findall("hal")}
            if current & names:
                raise ValueError(f"conflicting graphics HAL remains in {path}")

        context_text = file_from(ext4, "vendor/etc/selinux/vendor_file_contexts").decode()
        for name in ("hal_graphics_allocator_default_exec", "mapper\\.minigbm",
                     "libminigbm_gralloc", "libui", "/dev/dri/card",
                     "/dev/dri/renderD", "android\\.hardware\\.graphics\\."):
            if name not in context_text:
                raise ValueError(f"missing vendor file context {name}")
        ueventd = file_from(ext4, "vendor/etc/ueventd.rc").decode()
        for rule in ("/dev/dri/card0 0660 system graphics",
                     "/dev/dri/renderD128 0666 system graphics",
                     "/sys/class/backlight/ae94000.dsi.0 bl_power 0664 system graphics",
                     "/sys/class/backlight/ae94000.dsi.0 brightness 0664 system graphics"):
            if rule not in ueventd:
                raise ValueError(f"missing DRM ueventd rule {rule}")

        if "/dev/dri/renderD128 u:object_r:gpu_device:s0" not in context_text.splitlines():
            raise ValueError("incorrect render node type")
        if "/dev/dri u:object_r:gpu_device:s0" not in context_text.splitlines():
            raise ValueError("incorrect DRM directory type")
        if label(ext4, "/vendor/bin/munch-gfxlog") != "u:object_r:munch_gfxlog_exec:s0":
            raise ValueError("missing graphics log service label")
        if not panel:
            if not file_from(ext4, "policy/odm_sepolicy.cil").endswith(
                    (ROOT/"graphics/diagnostic.cil").read_bytes()):
                raise ValueError("missing graphics log policy")
            if '(genfscon sysfs "/devices/platform/soc@0/c440000.spmi/spmi-0/0-02/c440000.spmi:pmic@2:typec@1500/power_supply/tcpm-source-psy-c440000.spmi:pmic@2:typec@1500" (u object_r sysfs_batteryinfo ((s0) (s0))))' not in file_from(ext4, "policy/odm_sepolicy.cil").decode():
                raise ValueError("missing exact RAM-only tcpm power supply label")
            if '(genfscon sysfs "/devices/platform/soc@0/8c0000.geniqup/888000.i2c/i2c-16/16-0055/power_supply/bq27z561-0/wakeup" (u object_r sysfs_wakeup ((s0) (s0))))' not in file_from(ext4, "policy/odm_sepolicy.cil").decode():
                raise ValueError("missing exact RAM-only power supply wakeup label")
            with gzip.open(unpack/"vendor_boot.img/vendor_ramdisk", "rb") as archive:
                init_bin = sp.check_output(["cpio", "-i", "--quiet", "--to-stdout", "init"],
                                           input=archive.read())
            for odm_path in (b"/rom/odm/etc/permissions/sku_nfc", b"/rom/odm/etc/vintf"):
                if odm_path not in init_bin:
                    raise ValueError(f"missing ODM NFC/SE mask in first-stage init: {odm_path.decode()}")
        if '(genfscon sysfs "/devices/platform/soc@0/ae00000.display-subsystem/ae94000.dsi/ae94000.dsi.0/backlight/ae94000.dsi.0" (u object_r vendor_sysfs_graphics ((s0) (s0))))' not in file_from(ext4, "policy/odm_sepolicy.cil").decode():
            raise ValueError("missing exact RAM-only panel backlight label")
        if "mapper/minigbm u:object_r:hal_graphics_mapper_service:s0" not in file_from(
                ext4, "vendor_service_contexts").decode().splitlines():
            raise ValueError("missing mapper service context")
        if "interface aidl android.hardware.graphics.allocator.IAllocator/default" not in rc:
            raise ValueError("missing init interface")
        for service in ((stage.ALLOCATOR, stage.COMPOSER, "bin/munch-gfxlog") +
                        (() if panel else (stage.BT_BINARY,))):
            stat = run(["debugfs", "-R", "stat /vendor/"+service, ext4], text=True)
            if not re.search(r"Type: regular\s+Mode:\s+0755\b", stat):
                raise ValueError(service+" is not executable in vendor_boot")
        packed = base / "vendor"
        packed.mkdir()
        for folder in ("bin", "lib", "lib64"):
            run(["debugfs", "-R", f"rdump /vendor/{folder} {packed}", ext4])
        cf = stage.ALLOCATOR_PRIVATE | {stage.ALLOCATOR, "lib64/hw/mapper.minigbm.so"}
        donor_expected = {k: v for k, v in stage.DONOR_FILES.items()
                          if not panel or k == "lib64/libminigbm_gralloc_msm.so"}
        expected_files = {**stage.MESA_FILES, **donor_expected,
                          **{name: stage.CF_FILES[name] for name in cf}}
        for name, digest in expected_files.items():
            stage.sha(packed/name, digest)
        for name in stage.STOCK_SPHAL:
            if (packed/name).read_bytes() != stage.vendor_file(name):
                raise ValueError("unexpected vendor client library "+name)
        for lib in packed.rglob("*.so"):
            name = str(lib.relative_to(packed))
            kind = "vendor_file" if name in stage.ALLOCATOR_PRIVATE | stage.HWC_PRIVATE | stage.BT_PRIVATE | {stage.CAMERA_MODULE} else "same_process_hal_file"
            if label(ext4, "/vendor/"+name) != f"u:object_r:{kind}:s0":
                raise ValueError("incorrect library context "+name)
        from elfcheck import audit
        problems = audit(packed)
        if problems:
            raise ValueError("vendor graphics ELF closure failed: " + "; ".join(problems[:10]))

        for name, content in stage.composer_files(image_dir / "composer.apex").items():
            if file_from(ext4, "vendor/"+name) != content:
                raise ValueError("DRM composer input differs: "+name)
        if label(ext4, "/vendor/"+stage.COMPOSER) != "u:object_r:hal_graphics_composer_default_exec:s0":
            raise ValueError("incorrect DRM composer label")
        check_manifest(ext4, "vendor/"+stage.HWC_XML, "aidl",
                       "android.hardware.graphics.composer3", "5", "IComposer/default")
        init_rc = file_from(ext4, "init.rc").decode()
        init_lines = init_rc.splitlines()
        commands = [line.strip() for line in init_lines]
        if commands.count("mkdir /data/misc/adb 02750 system shell") != 1 or any(
                cmd.startswith(("start adbd", "service adbd ")) or
                (cmd.startswith("import ") and "init.usb" in cmd) for cmd in commands):
            raise ValueError("expected only the RAM ADB directory without USB init or adbd")
        if "service munch-set-fstrim" in init_rc or "start munch-set-fstrim" in init_rc:
            raise ValueError("unexpected first boot maintenance setting service")
        for line in init_lines:
            if line.startswith("mkdir /data/") and line.split()[1].count("/") == 2:
                if " encryption=None" not in line:
                    raise ValueError("top-level /data mkdir lacks encryption=None: " + line)
            if line.startswith("mkdir ") and "encryption=None" in line and " key=" in line:
                raise ValueError("key option is invalid with encryption=None: " + line)
        if "encryption=Require" in init_rc or "encryption=DeleteIfNecessary" in init_rc or "encryption=Attempt" in init_rc:
            raise ValueError("unexpected FBE encryption action on volatile RAM data")
        ir = ET.fromstring(file_from(ext4, "vendor/"+stage.IR_FEATURE))
        if ir.tag != "permissions" or len(ir):
            raise ValueError("unexpected IR feature in RAM vendor")
        check_manifest(ext4, "vendor/"+stage.HEALTH_XML, "aidl",
                       "android.hardware.health", "3", "IHealth/default")
        health = file_from(ext4, "vendor/"+stage.HEALTH_RC).decode()
        if ("import /dev/trial/vendor/"+stage.HEALTH_RC not in init_rc.splitlines() or
                "service vendor.health-default " not in health or "charger" in health or
                "SYS_BOOT" in health):
            raise ValueError("expected standalone health monitor")
        check_manifest(ext4, "vendor/"+stage.AUDIO_XML, "hidl",
                       "android.hardware.audio", None, "@6.0::IDevicesFactory/default")
        check_manifest(ext4, "vendor/"+stage.AUDIO_XML, "hidl",
                       "android.hardware.audio.effect", None, "@6.0::IEffectsFactory/default")
        audio_rc = file_from(ext4, "vendor/"+stage.AUDIO_RC).decode()
        if ("import /system/etc/init/audioserver.rc" not in init_lines or
                "import /dev/trial/vendor/"+stage.AUDIO_RC not in init_lines or
                "service vendor.audio-hal /vendor/bin/hw/android.hardware.audio.service" not in audio_rc):
            raise ValueError("missing audioserver or stub audio HAL service")
        audio_policy = ET.fromstring(file_from(ext4, "vendor/"+stage.AUDIO_POLICY_XML))
        modules = [m.get("name") for m in audio_policy.findall("modules/module")]
        if modules != ["primary"]:
            raise ValueError(f"unexpected audio policy modules: {modules}")
        audio_effects = file_from(ext4, "vendor/"+stage.AUDIO_EFFECTS_XML).decode()
        for banned in ("libqcom", "libswdap", "libmisoundfx", "libvolumelistener"):
            if banned in audio_effects:
                raise ValueError(f"unexpected QTI/vendor audio effect library {banned}")
        if property_value(file_from(ext4, "build.prop"), "ro.zygote.disable_gl_preload") != "true":
            raise ValueError("unexpected Zygote graphics preload setting")
        if property_value(file_from(ext4, "build.prop"), "ro.cp_system_other_odex") != "0":
            raise ValueError("RAM profile must not request a postinstall copy")
        if "cppreopts.rc" in init_rc or "setprop sys.cppreopt" in init_rc:
            raise ValueError("unexpected postinstall script or completion override")
        for name in ("installd", "idmap2d", "gatekeeperd", "storaged"):
            if (f"import /system/etc/init/{name}.rc" not in init_lines or
                    f"    start {name}" not in init_lines or
                    init_lines.index(f"    start {name}") < init_lines.index("    class_start core")):
                raise ValueError(f"missing RAM data service {name}")
        if not panel:
            if "    chmod 0222 /sys/kernel/tracing/trace_marker" not in init_lines:
                raise ValueError("missing trace_marker mode 0222 rule for webview_zygote")
            for rc_name in ("mediaserver_dynamic", "mediaextractor", "mediametrics", "media.codeclist.generator"):
                if f"import /system/etc/init/{rc_name}.rc" not in init_lines:
                    raise ValueError(f"missing media service import {rc_name}")
            if "import /system_ext/etc/init/wificond.rc" not in init_lines:
                raise ValueError("missing wificond import")
            for vrc in (stage.SUPPLICANT_RC, stage.BT_RC, stage.CAMERA_RC):
                if f"import /dev/trial/vendor/{vrc}" not in init_lines:
                    raise ValueError(f"missing wireless/camera vendor RC import {vrc}")
            for svc in ("mediametrics", "mediaextractor", "media.swcodec", "media", "cameraserver", "wificond"):
                if (f"    start {svc}" not in init_lines or
                        init_lines.index(f"    start {svc}") < init_lines.index("    class_start core")):
                    raise ValueError(f"missing service start {svc}")
            if label(ext4, "/vendor/" + stage.CAMERA_MODULE) != "u:object_r:vendor_file:s0":
                raise ValueError("incorrect camera HAL module label")
            check_manifest(ext4, "vendor/" + stage.CAMERA_XML, "hidl",
                           "android.hardware.camera.provider", None, "@2.4::ICameraProvider/legacy/0")
            if "/dev/rfkill 0600 root root" not in ueventd:
                raise ValueError("missing /dev/rfkill root-only ueventd rule")
            if "/dev/rfkill u:object_r:bt_device:s0" not in context_text.splitlines():
                raise ValueError("missing /dev/rfkill SELinux context")
            if label(ext4, "/vendor/apex/com.android.hardware.wifi.apex") != "u:object_r:vendor_apex_file:s0":
                raise ValueError("missing generic Wi-Fi HAL APEX in /vendor/apex")
            if label(ext4, "/vendor/" + stage.BT_BINARY) != "u:object_r:hal_bluetooth_default_exec:s0":
                raise ValueError("incorrect Bluetooth HAL exec label")
            check_manifest(ext4, "vendor/" + stage.BT_XML, "aidl",
                           "android.hardware.bluetooth", None, "IBluetoothHci/default")
            check_manifest(ext4, "vendor/" + stage.SUPPLICANT_XML, "aidl",
                           "android.hardware.wifi.supplicant", "5", "ISupplicant/default")
            for rel in stage.WIRELESS_FIRMWARE:
                if label(ext4, "/vendor/" + rel) != "u:object_r:vendor_firmware_file:s0":
                    raise ValueError("missing or mislabeled wireless firmware " + rel)
            dtb = unpack / "vendor_boot.img/dtb"
            for sym in ("pcie0", "uart6"):
                node = run(["fdtget", str(dtb), "/__symbols__", sym], text=True).strip()
                status = run(["fdtget", str(dtb), node, "status"], text=True).strip()
                if status != "okay":
                    raise ValueError(f"expected {sym} ({node}) enabled in DTB, got {status}")
            if "firmware_class.path=/vendor/firmware" not in args.split():
                raise ValueError("missing firmware_class.path=/vendor/firmware on cmdline")
        if "import /dev/trial/vendor/"+stage.HWC_RC not in init_rc.splitlines():
            raise ValueError("missing vendor composer import")
        if "import /dev/trial/vendor/etc/init/android.hardware.graphics.allocator-service.minigbm.rc" not in init_rc:
            raise ValueError("custom init does not import the RAM-only allocator service")
    print("PASS Android boot image v3 pair and image checksums")
    print("PASS timed and untimed vendor_boot differ only in the timeout field")
    print("PASS Android 17 AIDL allocator and native mapper VINTF")
    print("PASS packed allocator permissions, graphics libraries and ELF symbols")
    print("PASS SELinux labels, backlight access, stub audio HAL and removal of conflicting QTI HALs")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--panel", type=int, choices=(30, 31), help="verify a panel trial")
    main(parser.parse_args().panel)
