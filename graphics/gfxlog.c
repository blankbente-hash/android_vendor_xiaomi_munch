// SPDX-License-Identifier: Apache-2.0
// Send bounded graphics and framework diagnostics from the blank trial to USB.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct entry {
    uint16_t len, hdr;
    uint32_t pid, tid, sec, nsec, lid, uid;
};

static int wanted(uint32_t lid, const char *tag, const char *msg) {
    if (!strcmp(tag, "AdbService") || !strcmp(tag, "AdbDebuggingManager") ||
        !strcmp(tag, "UsbService") || !strcmp(tag, "DisplayDeviceRepository") ||
        !strcmp(tag, "LogicalDisplayMapper") ||
        (!strcmp(tag, "SystemServerTiming") && !strncmp(msg, "OnBootPhase_", 12) &&
         !strstr(msg, "_com.") && !strstr(msg, " took to complete:")) ||
        ((!strcmp(tag, "SystemServer") || !strcmp(tag, "System")) &&
         (strstr(msg, "Failure") || strstr(msg, "Exception"))) ||
        (!strcmp(tag, "ActivityManager") && (strstr(msg, "Process com.android.systemui (pid ") ||
         strstr(msg, "Process com.android.launcher3 (pid ") || strstr(msg, "Boot completed"))))
        return 7;
    if (!strcmp(tag, "drmhwc") && strstr(msg, "Encountered multiple cursor planes")) return 0;
    if (!strcmp(tag, "PackageManager") && strstr(msg, "collecting certs")) return 0;
    if (!strcmp(tag, "libEGL") && strstr(msg, "Mismatch on keySize")) return 0;
    if (!strcmp(tag, "PackageManagerTiming") || !strcmp(tag, "PackageManagerTimingAsync") ||
        !strcmp(tag, "PackageManager") || !strcmp(tag, "PackageManagerService") ||
        !strcmp(tag, "ApexManager") || !strcmp(tag, "SystemServer") ||
        !strcmp(tag, "MunchTrial") || !strcmp(tag, "BatteryService") ||
        !strcmp(tag, "HealthServiceWrapper") ||
        !strcmp(tag, "OverlayConfig") || !strcmp(tag, "UserManagerService"))
        return strstr(msg, " took to complete:") ? 0 : 5;
    if (!strcmp(tag, "SystemServerTiming") || !strcmp(tag, "SystemServerTimingAsync"))
        return (strstr(msg, " took to complete:") || strstr(msg, "_com.")) ? 0 : 3;
    if (!strcmp(tag, "ServiceManager") || !strcmp(tag, "Watchdog") ||
        !strcmp(tag, "SensorService") || !strcmp(tag, "DisplayManagerService") ||
        !strcmp(tag, "LocalDisplayAdapter") || !strcmp(tag, "DisplayPowerController") ||
        !strcmp(tag, "libbinder.BackendUnifiedServiceManager") ||
        !strcmp(tag, "IdmapDaemon") || !strcmp(tag, "HidlServiceManagement") ||
        !strcmp(tag, "Installer") || !strcmp(tag, "SystemConfig") ||
        !strcmp(tag, "AudioService") || !strcmp(tag, "AudioFlinger") ||
        !strcmp(tag, "AudioPolicyService") || !strcmp(tag, "AudioPolicyManager") ||
        !strcmp(tag, "APM_AudioPolicyManager") || !strcmp(tag, "AudioSystem") ||
        !strcmp(tag, "audiohalservice") || !strcmp(tag, "DevicesFactoryHAL") ||
        !strcmp(tag, "EffectsFactoryHAL") || !strcmp(tag, "audio_hw_primary") ||
        !strcmp(tag, "audioserver")) return 4;
    if (!strcmp(tag, "android.hardware.bluetooth.service.default") ||
        !strcmp(tag, "aidl.android.hardware.bluetooth.service.default") ||
        !strcmp(tag, "BluetoothManagerService") || !strcmp(tag, "BluetoothAdapterService") ||
        !strcmp(tag, "AdapterService") || !strcmp(tag, "bt_hci") ||
        !strcmp(tag, "bt_btif") || !strcmp(tag, "bt_shim") || !strcmp(tag, "bt_main") ||
        !strcmp(tag, "bluetooth") || !strcmp(tag, "bluetooth-a2dp")) return 10;
    if (!strcmp(tag, "camera_munch") || !strcmp(tag, "CameraService") ||
        !strcmp(tag, "CameraProviderManager") || !strcmp(tag, "Camera3-Device") ||
        !strcmp(tag, "Camera2ClientBase") || !strncmp(tag, "CamPrvdr@", 9) ||
        !strncmp(tag, "CamDev@", 7) || !strcmp(tag, "CamX") ||
        !strcmp(tag, "Aperture") || !strcmp(tag, "CameraX") ||
        !strcmp(tag, "Camera2CameraImpl")) return 11;
    if (!strcmp(tag, "LocationTZDetector") || !strcmp(tag, "LocationManagerService") ||
        !strcmp(tag, "StorageManagerService") || !strcmp(tag, "Vold") ||
        !strcmp(tag, "vold") || !strcmp(tag, "WifiService") ||
        !strcmp(tag, "WifiNative") || !strcmp(tag, "WifiHalAidlImpl") ||
        !strcmp(tag, "WifiVendorHal") || !strcmp(tag, "SupplicantStaIfaceHalAidlImpl") ||
        !strcmp(tag, "wpa_supplicant") || !strcmp(tag, "wificond") ||
        !strcmp(tag, "android.hardware.wifi-service")) return 6;
    if (!strcmp(tag, "AndroidRuntime") || !strcmp(tag, "Zygote") ||
        !strcmp(tag, "SystemServiceManager"))
        return 2;
    if (lid == 4 && !strcmp(tag, "DEBUG"))
        return !strncmp(msg, "Abort message:", 14) || !strncmp(msg, "Cmdline:", 8) ||
               (strstr(msg, " pc ") && (strstr(msg, "libui.") || strstr(msg, "mapper.") ||
                                         strstr(msg, "composer") || strstr(msg, "surfaceflinger")));
    const char *tags[] = {"SurfaceFlinger", "drmhwc", "libEGL", "libGLESv2", "Gralloc5",
                         "Gralloc4", "Gralloc", "GraphicBufferMapper", "GraphicBufferAllocator",
                         "drm_hwcomposer", "HWC3", "minigbm", "MESA", "linker", "libvndksupport"};
    for (size_t i = 0; i < sizeof(tags)/sizeof(tags[0]); ++i)
        if (!strcmp(tag, tags[i])) return 1;
    return 0;
}

int main(void) {
    const char *file = getenv("ANDROID_FILE__dev_kmsg");
    if (!file || atoi(file) < 3) return 2;
    int output = atoi(file);
    const struct sockaddr_un addr = {.sun_family = AF_UNIX, .sun_path = "/dev/socket/logdr"};
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    const char request[] = "stream lids=0,3,4";
    if (fd < 0 || connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) ||
        write(fd, request, sizeof(request)-1) != sizeof(request)-1) {
        dprintf(output, "<5>munch-gfx: logdr error %d\n", errno);
        return 3;
    }
    dprintf(output, "<5>munch-gfx: reader online\n");
    const unsigned limit[] = {0, 80, 100, 420, 140, 160, 180, 96, 96, 48, 140, 160};
    unsigned count[sizeof(limit)/sizeof(limit[0])] = {0};
    uint32_t server = 0;
    uint32_t ui_dump = 0;
    for (unsigned emitted = 0; emitted < 1660;) {
        char data[5121];
        struct entry e;
        ssize_t n = recv(fd, data, sizeof(data)-1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 4;
        if ((size_t)n < sizeof(e)) continue;
        memcpy(&e, data, sizeof(e));
        if (e.hdr < sizeof(e) || e.len < 4 || e.hdr + e.len != n ||
            data[e.hdr] < 3) continue;
        data[n] = '\0';
        char *tag = data + e.hdr + 1;
        char *msg = memchr(tag, 0, e.len - 1);
        if (!msg || ++msg >= data+n) continue;
        if (!strcmp(tag, "DefaultPermGrantPolicy") && strstr(msg, "Permission not found")) continue;
        int group = wanted(e.lid, tag, msg);
        // Crash dump writers use the app UID. Restrict app output to
        // launcher and System UI exceptions and native crash frames.
        if (e.lid == 4 && !strcmp(tag, "DEBUG") && !strncmp(msg, "Cmdline: ", 9)) {
            msg[strcspn(msg, "\r\n")] = 0;
            ui_dump = (!strcmp(msg + 9, "com.android.systemui") ||
                       !strcmp(msg + 9, "com.android.launcher3") ||
                       !strcmp(msg + 9, "com.android.bluetooth") ||
                       !strcmp(msg + 9, "com.android.camera") ||
                       !strcmp(msg + 9, "org.lineageos.aperture")) ? e.pid : 0;
        }
        if (e.lid == 4 && ui_dump && e.pid == ui_dump && !strcmp(tag, "DEBUG") &&
            (!strncmp(msg, "Cmdline:", 8) || !strncmp(msg, "pid:", 4) ||
             !strncmp(msg, "signal ", 7) || !strncmp(msg, "Abort message:", 14) ||
             strstr(msg, " pc "))) group = 8;
        else if (e.lid == 4 && !strcmp(tag, "AndroidRuntime") &&
                 (strstr(msg, "Process: com.android.systemui,") ||
                  strstr(msg, "Process: com.android.launcher3,") ||
                  strstr(msg, "Process: com.android.bluetooth,") ||
                  strstr(msg, "Process: com.android.camera,") ||
                  strstr(msg, "Process: org.lineageos.aperture,"))) group = 8;
        else if (e.uid == 1002 && data[e.hdr] >= 5) {
            group = 10;
        }
        else if (e.uid >= 10000) {
            if (data[e.hdr] < 5 || (strcmp(tag, "MESA") && strcmp(tag, "vulkan") &&
                strcmp(tag, "HWUI") && strcmp(tag, "libEGL") && strcmp(tag, "Adreno") &&
                strcmp(tag, "Mesa") && strcmp(tag, "freedreno") && strcmp(tag, "turnip") &&
                strcmp(tag, "Gralloc5") && strcmp(tag, "minigbm"))) continue;
            group = 9;
        }
        if (e.uid == 1000 && !strcmp(tag, "SystemServerTiming")) server = e.pid;
        if (group != 7 && server && server == e.pid && e.uid == 1000 &&
            (strstr(msg, "Waiting for") || strstr(msg, "waiting for") ||
             strstr(msg, "timed out") || strstr(msg, "not ready") ||
             strstr(msg, "Failed to connect") || strstr(msg, "not found"))) group = 6;
        int min_priority = 5;
        if (group == 1 && !strcmp(tag, "drmhwc")) min_priority = 4;
        if (!strcmp(tag, "DisplayManagerService") &&
            (strstr(msg, "Display device added") || strstr(msg, "Display device changed")))
            min_priority = 4;
        if (!strcmp(tag, "SurfaceFlinger") &&
            (strstr(msg, "Boot is finished") || strstr(msg, "Display ")))
            min_priority = 4;
        if ((!strcmp(tag, "AudioPolicyService") && strstr(msg, "AudioPolicy created")) ||
            (!strcmp(tag, "AudioFlinger") && strstr(msg, "Using module ")))
            min_priority = 4;
        if (!group || (group < 5 && group != 3 && data[e.hdr] < min_priority) ||
            (group == 2 && data[e.hdr] < 6) || count[group] >= limit[group]) continue;
        ++count[group];
        if (group == 2 || group == 7 || group == 8) {
            char *cause = msg;
            while ((cause = strstr(cause, "Caused by:")) != NULL) {
                msg = cause;
                cause += 10;
            }
        }
        for (char *p = msg; *p; ++p)
            if ((unsigned char)*p < 32) *p = ' ';
        dprintf(output, "<5>munch-gfx: %u %.40s %.680s\n", e.pid, tag, msg);
        ++emitted;
    }
    return 0;
}
