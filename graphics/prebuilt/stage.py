"""Assemble verified graphics prebuilts into the volatile Path A vendor layer."""
from pathlib import Path
import hashlib
import os
import re
import shutil
import subprocess as sp
import tempfile
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parents[2]
CACHE = ROOT / "graphics/prebuilt/cache"
STOCK = Path.home() / ".cache/munch-caf-build/caf_build/vendor.img"
DONOR = CACHE / "donor/files"
MESA_ARCHIVE_SHA512 = (
    "f8624268bf5f10d9665a20e241513c48aa6675f093f9251cef9a90051f7f9405"
    "79e99ae5f61bbc1a795eada117f576f0cec4ed391ff20dee6fd49f89356748ea"
)
SM8X50_SUPER_SHA256 = "6d15faa09533801fd0fb61f4f05f1e483b0010415df19601d23527bee9f5bc8f"
COMPOSER_SHA256 = "fba7468de15bcb5b4fd053f66d7ff72c27f8ee5e2eb65232fa703daf20239e8d"
MESA_FILES = {
    "lib/egl/libEGL_mesa.so": "a0d5f49438c1c7463a5fc4d49bb4b634306aedc2767167550ec10cb78146b802",
    "lib/egl/libGLESv1_CM_mesa.so": "c018cfcfed0e13a8a94f9b76f3db2a309212463cf04d849220e3992e7bb4da3d",
    "lib/egl/libGLESv2_mesa.so": "6d2cffe4a7b7b0ef7493b58723139a16b0023026fc1079d12ea2bbec990cfb29",
    "lib/hw/vulkan.freedreno.so": "612c5502c902d4253261a2e71e3bd0a6cd9a3ca3912f94b2ae03516c55924de5",
    "lib/libgallium_dri.so": "3a2cadc053ab84ac201fb51e5368353014f856209b2738899e25a842d2b09090",
    "lib64/egl/libEGL_mesa.so": "dca967a9ccae3e6b652d56d0416b5b89ec9e5fdd6971e14b57b56b4abbdcf05b",
    "lib64/egl/libGLESv1_CM_mesa.so": "f21b07e59926b061c803e166f9f893db3beb4ee950c66f408bca41f4def9a6de",
    "lib64/egl/libGLESv2_mesa.so": "3bbc54bffda5083681b49c89e83241946dfddeaa8b4d0268b2dfb47ffd1f90bc",
    "lib64/libgallium_dri.so": "0ee0e8877e546748ed151b2ee18be0193517f1eeba974007b390fc3af8db1c5e",
    "lib64/hw/vulkan.freedreno.so": "a3c70209846619d869233e7328fffc2841d53c6150094416d10c05ac6487b0de",
}

DONOR_FILES = {
    "lib64/libminigbm_gralloc_msm.so":
        "5f3c6a21a891c23b871f746b2965df13163ef8ff8dc4536960f5a43aa0d357f2",
    "bin/hw/android.hardware.bluetooth-service.default":
        "97dea8fdf17766cb2eb979b30890778bf3be842449a060d721c753c8ef6c0e46",
    "lib64/android.hardware.bluetooth-V1-ndk.so":
        "1859f68fef2c28b10532b50af05d2eeba8c87d7139cd65979271a2d5075f3fd9",
}
BT_BINARY = "bin/hw/android.hardware.bluetooth-service.default"
BT_PRIVATE = {"lib64/android.hardware.bluetooth-V1-ndk.so"}
BT_RC = "etc/init/bluetooth-service-default.rc"
BT_XML = "etc/vintf/manifest/bluetooth-service-default.xml"
BT_XML_SHA256 = "bf59ccc73c58d67f90387517d9c62b16e0c65b0768c537f9d72bec821fd5daef"
SUPPLICANT_RC = "etc/init/android.hardware.wifi.supplicant-service.rc"
SUPPLICANT_XML = "etc/vintf/manifest/android.hardware.wifi.supplicant.xml"
WIRELESS_FIRMWARE = {
    "firmware/ath11k/QCA6390/hw2.0/amss.bin":
        "739ea31e62a6127bd06fcdd5e62301c9a343d220b8eccf8328a2380d0e82157e",
    "firmware/ath11k/QCA6390/hw2.0/board-2.bin":
        "93970714ae91a42a27b13c44d2465b9a595c2e1301db5dbe98c64bc6ca47b011",
    "firmware/ath11k/QCA6390/hw2.0/board.bin":
        "15ad28880f1f6461dd1b0bd9d502a2a1af8a5ebe9b005052a6a6cbffb742b5da",
    "firmware/ath11k/QCA6390/hw2.0/m3.bin":
        "140e8eaa93cb8d7eb8051887f848a69ce82da8c60de7bd81dc78b039b6c837db",
    "firmware/ath11k/QCA6390/hw2.0/regdb.bin":
        "108943027fd252c3104e716f43c7b5aea07b81200e170160f423b5281688d478",
    "firmware/qca/htbtfw20.tlv":
        "56073d2e776647010f7f4eccd42f8795eec8763afcf1ef5f65c3957493e101ce",
    "firmware/qca/htnv20.bin":
        "1bbc3bb6d75b4cca29e5eed0515e7349054e2ebb04be4499eb40af721f749e9c",
    "firmware/regulatory.db":
        "7e236caecd939c8ec98be4870bf30422f28ffef2565a38aaaa2d9ddabd0c2641",
    "firmware/regulatory.db.p7s":
        "50332f0db09b8bcc719235ec4985c27377f2cc2f42abb7b5dcf951866c5a888a",
}

CF_FILES = {
    "bin/hw/android.hardware.graphics.allocator-service.minigbm":
        "75601b94e8978667e5adcb712fc3216fe8bba58371f61bf6811e6b4dee79f698",
    "etc/com.google.cf.gralloc.rc":
        "14d8b47db2af07a30a07a651042882b1fce292ad53ff69d08c2eff4d863890d1",
    "etc/vintf/allocator.minigbm.xml":
        "bd1c73c24ad86515c9b08d05c92209ed275a5f551ce1df8ff77c6616630e6204",
    "etc/vintf/manifest/mapper.minigbm.xml":
        "89ea599e25d05f4316d88982b4ea9aa817add552da1817895d5e104e3a33d4c6",
    "lib64/android.hardware.common-V2-ndk.so":
        "63f222fa90ea3c1634abe0a345fbcb9605e7ce3fdf6a9f980210b72f2a25e0be",
    "lib64/android.hardware.graphics.allocator-V2-ndk.so":
        "c3944973c0d9545ef6ac9e21ac259a5de676e6b514a6aa5618c61f5c8a6b00c7",
    "lib64/android.hardware.graphics.allocator-V3-ndk.so":
        "a164f85076c60f7cd6bb94beb33870e30e0b731c133b3008c602d477ab0abc7a",
    "lib64/android.hardware.graphics.common-V7-ndk.so":
        "2dcdc2e9e3954e7f4861b0b9b303de8f03e9a1e5e68a48e2c5cf64ccf4f1188d",
    "lib64/libminigbm_gralloc4_utils.so":
        "6d53aea2045966e7020cf4d0eb45981be412110b8b181fec5ce30dd81ae0d8d1",
    "lib64/hw/mapper.minigbm.so":
        "62e492deebb9c99389526ff816eb30bf7a32616de6be73f030ac6591f6a70d3b",
}
CF_APEX_SHA256 = "7bae03ebe472cd3a0073b2e0998e5a48944a16dea7b0c1a019df8719af414963"
ALLOCATOR = "bin/hw/android.hardware.graphics.allocator-service.minigbm"
COMPOSER = "bin/hw/android.hardware.composer.hwc3-service.drm"
REPORTER = "lib64/drm_hwcomposer_atom_reporter.so"
HWC_PRIVATE = {REPORTER, "lib64/liblz4.so", "lib64/android.hardware.graphics.composer3-V5-ndk.so",
               "lib64/android.hardware.drm.common-V1-ndk.so"}
HWC_RC = "etc/init/hwc3-drm.rc"
HWC_XML = "etc/vintf/manifest/hwc3-drm.xml"
HEALTH_XML = "etc/vintf/manifest/android.hardware.health-service.qti.xml"
HEALTH_RC = "etc/init/android.hardware.health-service.qti.rc"
AUDIO_RC = "etc/init/android.hardware.audio.service.rc"
AUDIO_XML = "etc/vintf/manifest/android.hardware.audio.xml"
CAMERA_RC = "etc/init/android.hardware.camera.provider@2.4-service_64.rc"
CAMERA_XML = "etc/vintf/manifest/camera-provider-2-4.xml"
CAMERA_MODULE = "lib64/hw/camera.munch.so"
AUDIO_POLICY_XML = "etc/audio_policy_configuration.xml"
AUDIO_EFFECTS_XML = "etc/audio_effects.xml"
IR_FEATURE = "etc/permissions/android.hardware.consumerir.xml"
# libui loads all three old allocator clients, even with an AIDL server.
# File contexts alone do not relabel the read-only lower vendor partition.
STOCK_SPHAL = (
    "lib64/libui.so",
    "lib64/libaconfig_storage_read_api_cc.so",
    "lib64/android.hardware.graphics.allocator@2.0.so",
    "lib64/android.hardware.graphics.allocator@3.0.so",
    "lib64/android.hardware.graphics.allocator@4.0.so",
)
STOCK_SPHAL += tuple(path.replace("lib64/", "lib/") for path in STOCK_SPHAL)
ALLOCATOR_PRIVATE = {
    "lib64/android.hardware.graphics.allocator-V3-ndk.so",
    "lib64/libminigbm_gralloc4_utils.so",
}


def sha(path, expected, algorithm="sha256"):
    digest = hashlib.new(algorithm, path.read_bytes()).hexdigest()
    if not digest.startswith(expected):
        raise ValueError(f"unexpected checksum for {path}")


def check_sources():
    if not STOCK.is_file():
        raise FileNotFoundError(STOCK)
    sha(CACHE / "linaro.tgz", MESA_ARCHIVE_SHA512, "sha512")
    sha(CACHE / "sm8x50-super.img.gz", SM8X50_SUPER_SHA256)
    sha(ROOT / "ref/ci/com.android.hardware.graphics.composer.drm_hwcomposer.apex",
        COMPOSER_SHA256)
    for name, expected in MESA_FILES.items():
        sha(CACHE / name, expected)
    for name, expected in DONOR_FILES.items():
        sha(DONOR / name, expected)
    sha(DONOR / BT_XML, BT_XML_SHA256)
    for rel, expected in WIRELESS_FIRMWARE.items():
        sha(ROOT.parent / rel, expected)
    cf_apex = ROOT / "ref/ci/com.google.cf.gralloc.apex"
    sha(cf_apex, CF_APEX_SHA256)
    for name, expected in CF_FILES.items():
        sha(CACHE / "cf-gralloc" / name, expected)
    sp.run(["bash", str(Path(__file__).with_name("build_abi_compat.sh"))], check=True)
    compat = CACHE / "abi-compat/libminigbm_gralloc.so"
    if not compat.is_file():
        raise FileNotFoundError(compat)
    composer = ROOT / "ref/ci/com.android.hardware.graphics.composer.drm_hwcomposer.apex"
    with tempfile.TemporaryDirectory() as td, zipfile.ZipFile(composer) as package:
        manifest = package.read("apex_manifest.pb")
        if b"com.android.hardware.graphics.composer" not in manifest:
            raise ValueError("unexpected DRM composer APEX")
        payload = Path(td) / "apex_payload.img"
        payload.write_bytes(package.read("apex_payload.img"))
        sp.run(["avbtool", "verify_image", "--image", payload], check=True,
               stdout=sp.DEVNULL)
        service = sp.check_output(
            ["debugfs", "-R", "ls -p /bin/hw", payload], stderr=sp.DEVNULL
        ).decode()
        if "android.hardware.composer.hwc3-service.drm" not in service:
            raise ValueError("DRM composer service missing from APEX")
    with tempfile.TemporaryDirectory() as td, zipfile.ZipFile(cf_apex) as package:
        manifest = package.read("apex_manifest.pb")
        if b"com.google.cf.gralloc" not in manifest:
            raise ValueError("unexpected Android 17 minigbm APEX")
        payload = Path(td) / "apex_payload.img"
        payload.write_bytes(package.read("apex_payload.img"))
        sp.run(["avbtool", "verify_image", "--image", payload], check=True,
               stdout=sp.DEVNULL)
        service = sp.check_output(
            ["debugfs", "-R", "ls -p /bin/hw", payload], stderr=sp.DEVNULL
        ).decode()
        if "android.hardware.graphics.allocator-service.minigbm" not in service:
            raise ValueError("AIDL minigbm allocator service missing from APEX")
    return composer


def vendor_file(path):
    result = sp.check_output(["debugfs", "-R", "cat /" + path, STOCK],
                             stderr=sp.DEVNULL)
    if not result:
        raise ValueError(f"empty or missing stock vendor file {path}")
    return result


def copy_into(src, tree, relative):
    dest = tree / relative
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src, dest)
    return dest


def sanitize_fragment(raw, banned, source):
    doc = ET.fromstring(raw)
    before = [h.findtext("name") for h in doc.findall("hal")]
    for hal in list(doc.findall("hal")):
        if hal.findtext("name") in banned:
            doc.remove(hal)
    removed = set(before) - {h.findtext("name") for h in doc.findall("hal")}
    if removed != set(banned):
        raise ValueError(f"unexpected graphics HALs in {source}: {removed}")
    return ET.tostring(doc, encoding="unicode") + "\n"


def composer_files(composer):
    # The Cuttlefish APEX namespace failed to load the vendor mapper on munch.
    # Run the original binary in the same vendor namespace as the allocator.
    sha(composer, COMPOSER_SHA256)
    with tempfile.TemporaryDirectory() as td, zipfile.ZipFile(composer) as package:
        payload = Path(td) / "apex_payload.img"
        payload.write_bytes(package.read("apex_payload.img"))
        def read(name):
            data = sp.check_output(["debugfs", "-R", "cat /" + name, payload],
                                   stderr=sp.DEVNULL)
            if not data:
                raise ValueError("missing composer input " + name)
            return data
        rc = read("etc/hwc3-drm.apex.rc")
        prefix = b"/apex/com.android.hardware.graphics.composer/"
        if rc.count(prefix) != 1:
            raise ValueError("unexpected DRM composer RC")
        return {COMPOSER: read(COMPOSER), **{name: read(name) for name in HWC_PRIVATE},
                HWC_RC: rc.replace(prefix, b"/vendor/"),
                HWC_XML: read("etc/vintf/drm_hwcomposer_hwc3_apex_vintf")}


def make_vendor_tree(work, composer):
    tree = work / "graphics/vendor"
    if tree.exists():
        shutil.rmtree(tree)
    tree.mkdir(parents=True, exist_ok=True)

    props = vendor_file("build.prop").decode()
    edits = {
        "ro.hardware.egl": "mesa",
        "ro.hardware.vulkan": "freedreno",
        "ro.hardware.gralloc": "minigbm",
        "ro.hardware.audio.primary": "default",
        "ro.hardware.camera": "munch",
        "wifi.interface": "wlan0",
        "ro.bluetooth.a2dp_offload.supported": "false",
        "persist.bluetooth.a2dp_offload.disabled": "true",
    }
    lines = props.splitlines()
    for key, value in edits.items():
        matches = [i for i, line in enumerate(lines)
                   if line.partition("=")[0] == key]
        if len(matches) > 1:
            raise ValueError(f"duplicate {key} in vendor build.prop")
        line = f"{key}={value}"
        if matches:
            lines[matches[0]] = line
        else:
            lines.append(line)
    props = "\n".join(lines) + "\n"
    stock_props = vendor_file("build.prop").decode()
    if "ro.hardware.egl=adreno" not in stock_props:
        raise ValueError("unexpected stock EGL selection")
    if "ro.hardware.audio.primary=kona" not in stock_props:
        raise ValueError("unexpected stock primary audio HAL selection")
    (tree / "build.prop").write_text(props)

    for rel in MESA_FILES:
        copy_into(CACHE / rel, tree, rel)
    contexts = (ROOT / "ref/policy/vendor/selinux/vendor_file_contexts").read_text()
    # Replace the exact stock match, which takes priority over a regex.
    contexts, count = re.subn(r"^/dev/dri/renderD128[ \t]+u:object_r:graphics_device:s0$",
                              "/dev/dri/renderD128 u:object_r:gpu_device:s0",
                              contexts, flags=re.M)
    if count != 1:
        raise ValueError("unexpected render node context")
    extra = [
        r"/dev/dri u:object_r:gpu_device:s0",
        r"/(vendor|system/vendor)/bin/hw/android\.hardware\.composer\.hwc3-service\.drm u:object_r:hal_graphics_composer_default_exec:s0",
        r"/(vendor|system/vendor)/bin/munch-gfxlog u:object_r:munch_gfxlog_exec:s0",
        r"/(vendor|system/vendor)/bin/hw/android\.hardware\.graphics\.allocator-service\.minigbm u:object_r:hal_graphics_allocator_default_exec:s0",
        r"/(vendor|system/vendor)/lib64/egl/lib(EGL_mesa|GLESv1_CM_mesa|GLESv2_mesa)\.so u:object_r:same_process_hal_file:s0",
        r"/(vendor|system/vendor)/lib64/libgallium_dri\.so u:object_r:same_process_hal_file:s0",
        r"/(vendor|system/vendor)/lib64/libminigbm_gralloc(_msm)?\.so u:object_r:same_process_hal_file:s0",
        r"/(vendor|system/vendor)/lib64/hw/(mapper\.minigbm|vulkan\.freedreno)\.so u:object_r:same_process_hal_file:s0",
        r"/dev/dri/card[0-9]+ u:object_r:graphics_device:s0",
        r"/dev/dri/renderD[0-9]+ u:object_r:gpu_device:s0",
        r"/dev/rfkill u:object_r:bt_device:s0",
    ]
    for rel in STOCK_SPHAL + tuple(n for n in MESA_FILES if n.startswith("lib/")):
        extra.append("/(vendor|system/vendor)/" + re.escape(rel) +
                     " u:object_r:same_process_hal_file:s0")
    for line in extra:
        if line not in contexts.splitlines():
            contexts += line + "\n"
    context_path = tree / "etc/selinux/vendor_file_contexts"
    context_path.parent.mkdir(parents=True, exist_ok=True)
    context_path.write_text(contexts)
    ndk = Path(os.environ.get("ANDROID_NDK_HOME", Path.home() / "Android/Sdk/ndk/27.2.12479018"))
    cc = ndk / "toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android34-clang"
    (tree / "bin").mkdir(exist_ok=True)
    sp.run([cc, "-Wall", "-Wextra", "-Werror", "-O2", "-static", "-s",
            ROOT / "graphics/gfxlog.c", "-o", tree / "bin/munch-gfxlog"], check=True)
    (tree / "lib64/hw").mkdir(parents=True, exist_ok=True)
    sp.run([cc, "-Wall", "-Wextra", "-Werror", "-O3", "-shared", "-fPIC",
            ROOT / "graphics/camera_munch.c", "-llog", "-lm", "-ldl",
            "-o", tree / CAMERA_MODULE], check=True)
    allocator = CACHE / "cf-gralloc"
    for rel in CF_FILES:
        if rel.startswith("etc/vintf/"):
            target = "etc/vintf/manifest/allocator.minigbm.xml" if rel.endswith("allocator.minigbm.xml") else "etc/vintf/manifest/mapper.minigbm.xml"
            copy_into(allocator / rel, tree, target)
        elif rel == ALLOCATOR:
            copy_into(allocator / rel, tree, rel).chmod(0o755)
        elif rel in ALLOCATOR_PRIVATE or rel == "lib64/hw/mapper.minigbm.so":
            copy_into(allocator / rel, tree, rel)
    copy_into(DONOR / "lib64/libminigbm_gralloc_msm.so", tree,
              "lib64/libminigbm_gralloc_msm.so")
    copy_into(CACHE / "abi-compat/libminigbm_gralloc.so", tree,
              "lib64/libminigbm_gralloc.so")
    rc = (allocator / "etc/com.google.cf.gralloc.rc").read_text()
    apex_service = "/apex/com.google.cf.gralloc/bin/hw/"
    if rc.count(apex_service) != 1:
        raise ValueError("unexpected minigbm allocator init service path")
    rc = rc.replace(apex_service, "/vendor/bin/hw/")
    service = "service vendor.graphics.allocator /vendor/bin/hw/android.hardware.graphics.allocator-service.minigbm\n"
    if rc.count(service) != 1:
        raise ValueError("unexpected minigbm allocator service declaration")
    rc = rc.replace(service, service +
                    "    interface aidl android.hardware.graphics.allocator.IAllocator/default\n")
    rc_path = tree / "etc/init/android.hardware.graphics.allocator-service.minigbm.rc"
    rc_path.parent.mkdir(parents=True, exist_ok=True)
    rc_path.write_text(rc.rstrip() + """

service vendor.munch-gfxlog /vendor/bin/munch-gfxlog
    class early_hal
    user log
    group log
    file /dev/kmsg w
    oneshot
""")
    for rel in STOCK_SPHAL:
        (tree / rel).write_bytes(vendor_file(rel))
    ueventd = vendor_file("etc/ueventd.rc").decode()
    device_rules = (
        # Match the Linaro split. Apps render via the SELinux gpu_device
        # node, while modesetting stays restricted to system/graphics.
        "/dev/dri/card0 0660 system graphics",
        "/dev/dri/renderD128 0666 system graphics",
        # Keep /dev/rfkill root-only: the donor AOSP btlinux NetBluetoothMgmt
        # binary passes block=1 to rfkill_event.soft on openHci(), which
        # soft-blocks hci0 and makes bind(HCI_CHANNEL_USER) fail with ERFKILL.
        # With 0600 root:root, DAC rejects open() before SELinux (0 AVCs),
        # btlinux logs rfkill unavailable and proceeds, hci0 stays unblocked
        # (rfkill_default_state=1), and closeHci() powers it off via hci_sock.
        "/dev/rfkill 0600 root root",
    )
    for rule in device_rules:
        existing = [line.strip() for line in ueventd.splitlines()
                    if line.strip().startswith(rule.split()[0] + " ")]
        if existing and existing != [rule]:
            raise ValueError(f"conflicting stock ueventd rule for {rule.split()[0]}")
        if not existing:
            ueventd = ueventd.rstrip() + "\n" + rule + "\n"
    backlight_rules = (
        "/sys/class/backlight/ae94000.dsi.0 bl_power 0664 system graphics",
        "/sys/class/backlight/ae94000.dsi.0 brightness 0664 system graphics",
    )
    for rule in backlight_rules:
        key = tuple(rule.split()[:2])
        existing = [line.strip() for line in ueventd.splitlines()
                    if tuple(line.split()[:2]) == key]
        if existing and existing != [rule]:
            raise ValueError(f"conflicting stock ueventd rule for {' '.join(key)}")
        if not existing:
            ueventd = ueventd.rstrip() + "\n" + rule + "\n"
    ueventd_path = tree / "etc/ueventd.rc"
    ueventd_path.parent.mkdir(parents=True, exist_ok=True)
    ueventd_path.write_text(ueventd)
    for rel, data in composer_files(composer).items():
        (tree / rel).write_bytes(data)
    (tree / COMPOSER).chmod(0o755)
    # Reuse only the normal health monitor. Never start the off-mode
    # charger service or import stock vendor init actions.
    health = vendor_file(HEALTH_RC).decode().split("service vendor.charger ", 1)[0].strip()
    if health.splitlines() != [
            "service vendor.health-default /vendor/bin/hw/android.hardware.health-service.qti",
            "    class hal", "    user system", "    group system",
            "    capabilities WAKE_ALARM BLOCK_SUSPEND", "    file /dev/kmsg w"]:
        raise ValueError("stock health service definition changed")
    (tree / HEALTH_RC).write_text(health + "\n")
    (tree / HEALTH_XML).write_bytes(vendor_file(HEALTH_XML))
    # Run stock HIDL 6.0 audio service backed by the AOSP stub HAL
    # (audio.primary.default.so) so audioserver publishes media.audio_flinger
    # and media.audio_policy without touching disabled ADSP or QTI ALSA nodes.
    audio_rc = vendor_file(AUDIO_RC).decode().strip()
    if audio_rc.splitlines() != [
            "service vendor.audio-hal /vendor/bin/hw/android.hardware.audio.service",
            "    class hal", "    user audioserver",
            "    # media gid needed for /dev/fm (radio) and for /data/misc/media (tee)",
            "    group audio camera drmrpc inet media mediadrm net_bt net_bt_admin net_bw_acct wakelock context_hub system",
            "    capabilities BLOCK_SUSPEND SYS_NICE",
            "    # setting RLIMIT_RTPRIO allows binder RT priority inheritance",
            "    rlimit rtprio 10 10", "    ioprio rt 4",
            "    task_profiles ProcessCapacityHigh HighPerformance",
            "    onrestart restart audioserver"]:
        raise ValueError("stock audio service definition changed")
    (tree / AUDIO_RC).write_text(audio_rc + "\n")
    # Stage stock HIDL 2.4 camera provider backed by our mainline CAMSS OV8856 Camera3 HAL.
    camera_rc = vendor_file(CAMERA_RC).decode().strip()
    if "service vendor.camera-provider-2-4 /vendor/bin/hw/android.hardware.camera.provider@2.4-service_64" not in camera_rc:
        raise ValueError("unexpected stock camera provider service definition")
    (tree / CAMERA_RC).write_text(camera_rc + "\n")
    (tree / CAMERA_XML).write_text("""<manifest version="1.0" type="device">
    <hal format="hidl">
        <name>android.hardware.camera.provider</name>
        <transport>hwbinder</transport>
        <fqname>@2.4::ICameraProvider/legacy/0</fqname>
    </hal>
</manifest>
""")
    # Stage stock AIDL V5 wpa_supplicant (paired with the generic AOSP Wi-Fi HAL APEX).
    supplicant_rc = vendor_file(SUPPLICANT_RC).decode().strip()
    if "service wpa_supplicant /vendor/bin/hw/wpa_supplicant" not in supplicant_rc:
        raise ValueError("unexpected stock wpa_supplicant service definition")
    (tree / SUPPLICANT_RC).write_text(supplicant_rc + "\n")
    (tree / SUPPLICANT_XML).write_bytes(vendor_file(SUPPLICANT_XML))
    # Stage AOSP btlinux AIDL Bluetooth HAL for mainline hci_qca (HCI_CHANNEL_USER).
    copy_into(DONOR / BT_BINARY, tree, BT_BINARY).chmod(0o755)
    for rel in BT_PRIVATE:
        copy_into(DONOR / rel, tree, rel)
    copy_into(DONOR / BT_XML, tree, BT_XML)
    (tree / BT_RC).write_text("""service vendor.bluetooth-default /vendor/bin/hw/android.hardware.bluetooth-service.default
    interface aidl android.hardware.bluetooth.IBluetoothHci/default
    class hal
    capabilities BLOCK_SUSPEND NET_ADMIN SYS_NICE
    user bluetooth
    group bluetooth
    task_profiles HighPerformance
""")
    # Mirror verified QCA6390 Wi-Fi/BT firmware into /vendor/firmware for post-chroot loads.
    for rel in WIRELESS_FIRMWARE:
        copy_into(ROOT.parent / rel, tree, rel)
    (tree / AUDIO_XML).write_text("""<manifest version="1.0" type="device">
    <hal format="hidl">
        <name>android.hardware.audio</name>
        <transport>hwbinder</transport>
        <fqname>@6.0::IDevicesFactory/default</fqname>
    </hal>
    <hal format="hidl">
        <name>android.hardware.audio.effect</name>
        <transport>hwbinder</transport>
        <fqname>@6.0::IEffectsFactory/default</fqname>
    </hal>
</manifest>
""")
    (tree / AUDIO_POLICY_XML).write_text("""<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<audioPolicyConfiguration version="1.0" xmlns:xi="http://www.w3.org/2001/XInclude">
    <globalConfiguration speaker_drc_enabled="false"/>
    <modules>
        <module name="primary" halVersion="2.0">
            <attachedDevices>
                <item>Speaker</item>
                <item>Earpiece</item>
                <item>Built-In Mic</item>
            </attachedDevices>
            <defaultOutputDevice>Speaker</defaultOutputDevice>
            <mixPorts>
                <mixPort name="primary output" role="source" flags="AUDIO_OUTPUT_FLAG_PRIMARY">
                    <profile name="" format="AUDIO_FORMAT_PCM_16_BIT"
                             samplingRates="48000" channelMasks="AUDIO_CHANNEL_OUT_STEREO"/>
                </mixPort>
                <mixPort name="primary input" role="sink">
                    <profile name="" format="AUDIO_FORMAT_PCM_16_BIT"
                             samplingRates="8000,11025,12000,16000,22050,24000,32000,44100,48000"
                             channelMasks="AUDIO_CHANNEL_IN_MONO,AUDIO_CHANNEL_IN_STEREO"/>
                </mixPort>
            </mixPorts>
            <devicePorts>
                <devicePort tagName="Earpiece" type="AUDIO_DEVICE_OUT_EARPIECE" role="sink">
                </devicePort>
                <devicePort tagName="Speaker" type="AUDIO_DEVICE_OUT_SPEAKER" role="sink">
                </devicePort>
                <devicePort tagName="Built-In Mic" type="AUDIO_DEVICE_IN_BUILTIN_MIC" role="source">
                </devicePort>
            </devicePorts>
            <routes>
                <route type="mix" sink="Earpiece" sources="primary output"/>
                <route type="mix" sink="Speaker" sources="primary output"/>
                <route type="mix" sink="primary input" sources="Built-In Mic"/>
            </routes>
        </module>
    </modules>
    <xi:include href="audio_policy_volumes.xml"/>
    <xi:include href="default_volume_tables.xml"/>
</audioPolicyConfiguration>
""")
    (tree / AUDIO_EFFECTS_XML).write_text("""<?xml version="1.0" encoding="UTF-8"?>
<audio_effects_conf version="2.0" xmlns="http://schemas.android.com/audio/audio_effects_conf/v2_0">
    <libraries>
        <library name="bundle" path="libbundlewrapper.so"/>
        <library name="reverb" path="libreverbwrapper.so"/>
        <library name="visualizer_sw" path="libvisualizer.so"/>
        <library name="downmix" path="libdownmix.so"/>
        <library name="loudness_enhancer" path="libldnhncr.so"/>
        <library name="dynamics_processing" path="libdynproc.so"/>
    </libraries>
    <effects>
        <effect name="bassboost" library="bundle" uuid="8631f300-72e2-11df-b57e-0002a5d5c51b"/>
        <effect name="virtualizer" library="bundle" uuid="1d4033c0-8557-11df-9f2d-0002a5d5c51b"/>
        <effect name="equalizer" library="bundle" uuid="ce772f20-847d-11df-bb17-0002a5d5c51b"/>
        <effect name="volume" library="bundle" uuid="119341a0-8469-11df-81f9-0002a5d5c51b"/>
        <effect name="reverb_env_aux" library="reverb" uuid="4a387fc0-8ab3-11df-8bad-0002a5d5c51b"/>
        <effect name="reverb_env_ins" library="reverb" uuid="c7a511a0-a3bb-11df-860e-0002a5d5c51b"/>
        <effect name="reverb_pre_aux" library="reverb" uuid="f29a1400-a3bb-11df-8ddc-0002a5d5c51b"/>
        <effect name="reverb_pre_ins" library="reverb" uuid="172cdf00-a3bc-11df-a72f-0002a5d5c51b"/>
        <effect name="visualizer" library="visualizer_sw" uuid="d069d9e0-8329-11df-9168-0002a5d5c51b"/>
        <effect name="downmix" library="downmix" uuid="93f04452-e4fe-41cc-91f9-e475b6d1d69f"/>
        <effect name="loudness_enhancer" library="loudness_enhancer" uuid="fa415329-2034-4bea-b5dc-5b381c8d1e2c"/>
        <effect name="dynamics_processing" library="dynamics_processing" uuid="e0e6539b-1781-7261-676f-6d7573696340"/>
    </effects>
</audio_effects_conf>
""")
    # ConsumerIrService treats a declared feature without a working HAL
    # as fatal. Keep the installed file untouched below the overlay.
    ir = ET.fromstring(vendor_file(IR_FEATURE))
    if (ir.tag != "permissions" or len(ir) != 1 or ir[0].tag != "feature"
            or ir[0].get("name") != "android.hardware.consumerir"):
        raise ValueError("unexpected IR feature declaration")
    ir.remove(ir[0])
    (tree / IR_FEATURE).parent.mkdir(exist_ok=True)
    (tree / IR_FEATURE).write_bytes(ET.tostring(ir))

    originals = {
        "etc/vintf/manifest/android.hardware.graphics.mapper-impl-qti-display.xml":
            {"android.hardware.graphics.mapper", "vendor.qti.hardware.display.mapper"},
        "etc/vintf/manifest/vendor.qti.hardware.display.allocator-service.xml":
            {"android.hardware.graphics.allocator", "vendor.qti.hardware.display.allocator"},
        "etc/vintf/manifest/vendor.qti.hardware.display.composer-service.xml":
            {"android.hardware.graphics.composer",
             "vendor.qti.hardware.display.composer", "vendor.display.color",
             "vendor.display.config", "vendor.display.postproc"},
    }
    for rel, banned in originals.items():
        content = sanitize_fragment(vendor_file(rel), banned, rel)
        (tree / rel).parent.mkdir(parents=True, exist_ok=True)
        (tree / rel).write_text(content)

    return tree


def layer_commands(work):
    composer = check_sources()
    tree = make_vendor_tree(work, composer)
    labels = {
        "build.prop": "vendor_configs_file",
        "etc/ueventd.rc": "vendor_configs_file",
        ALLOCATOR: "hal_graphics_allocator_default_exec",
        COMPOSER: "hal_graphics_composer_default_exec",
        **dict.fromkeys(HWC_PRIVATE, "vendor_file"),
        HWC_RC: "vendor_configs_file",
        HWC_XML: "vendor_configs_file",
        HEALTH_XML: "vendor_configs_file",
        HEALTH_RC: "vendor_configs_file",
        AUDIO_RC: "vendor_configs_file",
        AUDIO_XML: "vendor_configs_file",
        CAMERA_RC: "vendor_configs_file",
        CAMERA_XML: "vendor_configs_file",
        CAMERA_MODULE: "vendor_file",
        AUDIO_POLICY_XML: "vendor_configs_file",
        AUDIO_EFFECTS_XML: "vendor_configs_file",
        SUPPLICANT_RC: "vendor_configs_file",
        SUPPLICANT_XML: "vendor_configs_file",
        BT_BINARY: "hal_bluetooth_default_exec",
        **dict.fromkeys(BT_PRIVATE, "vendor_file"),
        BT_RC: "vendor_configs_file",
        BT_XML: "vendor_configs_file",
        **dict.fromkeys(WIRELESS_FIRMWARE, "vendor_firmware_file"),
        IR_FEATURE: "vendor_configs_file",
        "bin/munch-gfxlog": "munch_gfxlog_exec",
        "etc/init/android.hardware.graphics.allocator-service.minigbm.rc":
            "vendor_configs_file",
        "etc/selinux/vendor_file_contexts": "file_contexts_file",
        "etc/vintf/manifest/allocator.minigbm.xml": "vendor_configs_file",
        "etc/vintf/manifest/mapper.minigbm.xml": "vendor_configs_file",
        "etc/vintf/manifest/android.hardware.graphics.mapper-impl-qti-display.xml":
            "vendor_configs_file",
        "etc/vintf/manifest/vendor.qti.hardware.display.allocator-service.xml":
            "vendor_configs_file",
        "etc/vintf/manifest/vendor.qti.hardware.display.composer-service.xml":
            "vendor_configs_file",
        **dict.fromkeys(MESA_FILES, "same_process_hal_file"),
        **dict.fromkeys(STOCK_SPHAL, "same_process_hal_file"),
        **dict.fromkeys(ALLOCATOR_PRIVATE, "vendor_file"),
        "lib64/hw/mapper.minigbm.so": "same_process_hal_file",
        "lib64/libminigbm_gralloc.so": "same_process_hal_file",
        "lib64/libminigbm_gralloc_msm.so": "same_process_hal_file",
    }
    staged = {str(p.relative_to(tree)) for p in tree.rglob("*") if p.is_file()}
    if staged != set(labels):
        raise ValueError(f"graphics packaging mismatch: {staged ^ set(labels)}")
    dirs = {
        "": "vendor_file",
        "bin": "vendor_file",
        "bin/hw": "vendor_file",
        "etc": "vendor_configs_file",
        "etc/init": "vendor_configs_file",
        "etc/permissions": "vendor_configs_file",
        "etc/selinux": "vendor_configs_file",
        "etc/vintf": "vendor_configs_file",
        "etc/vintf/manifest": "vendor_configs_file",
        "firmware": "vendor_firmware_file",
        "firmware/ath11k": "vendor_firmware_file",
        "firmware/ath11k/QCA6390": "vendor_firmware_file",
        "firmware/ath11k/QCA6390/hw2.0": "vendor_firmware_file",
        "firmware/qca": "vendor_firmware_file",
        "lib": "vendor_file",
        "lib/egl": "vendor_file",
        "lib/hw": "vendor_hal_file",
        "lib64": "vendor_file",
        "lib64/egl": "vendor_file",
        "lib64/hw": "vendor_hal_file",
    }
    cmds = []
    for rel, label in dirs.items():
        dest = "/vendor" + ("/" + rel if rel else "")
        if rel:
            cmds.append("mkdir " + dest)
        cmds.append(f"ea_set {dest} security.selinux u:object_r:{label}:s0")
    for rel, label in labels.items():
        src = tree / rel
        dest = "/vendor/" + rel
        mode = "0100755" if rel.startswith("bin/") else "0100644"
        cmds += [f"write {src} {dest}", f"set_inode_field {dest} mode {mode}",
                 f"ea_set {dest} security.selinux u:object_r:{label}:s0"]
    return "\n".join(cmds) + "\n"
