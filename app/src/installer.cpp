#include "installer.h"
#include "config_manager.h"

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <ctype.h>
#include <orbis/libkernel.h>

#define BUNDLED_PAYLOAD_PATH       "/app0/assets/payload/morylepad.bin"
#define BUNDLED_PAYLOAD_FALLBACK   "/app0/payload/morylepad.bin"

#define TARGET_PAYLOAD_PATH        "/data/payloads/morylepad.bin"
#define TARGET_USER_PAYLOAD_PATH   "/user/data/payloads/morylepad.bin"

#define PAYLOADS_INI_PATH          "/data/GoldHEN/payloads.ini"
#define PAYLOADS_INI_USER_PATH     "/user/data/GoldHEN/payloads.ini"

static bool file_exists(const char* path) {
    int fd = sceKernelOpen(path, O_RDONLY, 0);
    if (fd >= 0) {
        sceKernelClose(fd);
        return true;
    }
    return false;
}

static bool read_entire_file(const char* path, std::vector<uint8_t>& out) {
    out.clear();
    int fd = sceKernelOpen(path, O_RDONLY, 0);
    if (fd < 0) return false;

    off_t size = sceKernelLseek(fd, 0, SEEK_END);
    if (size <= 0) {
        sceKernelClose(fd);
        return false;
    }
    sceKernelLseek(fd, 0, SEEK_SET);

    out.resize((size_t)size);
    size_t total = 0;
    while (total < (size_t)size) {
        ssize_t rd = sceKernelRead(fd, out.data() + total, (size_t)size - total);
        if (rd <= 0) break;
        total += rd;
    }
    sceKernelClose(fd);
    return (total == (size_t)size);
}

static bool read_text_file(const char* path, std::string& out) {
    out.clear();
    std::vector<uint8_t> buf;
    if (!read_entire_file(path, buf)) return false;
    out.assign((const char*)buf.data(), buf.size());
    return true;
}

static bool write_text_file(const char* path, const std::string& content) {
    int fd = sceKernelOpen(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    size_t total = 0;
    while (total < content.size()) {
        ssize_t wr = sceKernelWrite(fd, content.data() + total, content.size() - total);
        if (wr <= 0) break;
        total += wr;
    }
    sceKernelClose(fd);
    return (total == content.size());
}

static bool write_binary_file(const char* path, const void* data, size_t size) {
    int fd = sceKernelOpen(path, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd < 0) return false;
    size_t total = 0;
    const uint8_t* ptr = (const uint8_t*)data;
    while (total < size) {
        ssize_t wr = sceKernelWrite(fd, ptr + total, size - total);
        if (wr <= 0) break;
        total += wr;
    }
    sceKernelClose(fd);
    return (total == size);
}

static bool update_payloads_ini() {
    std::string content;
    bool found = read_text_file(PAYLOADS_INI_PATH, content);
    if (!found) {
        found = read_text_file(PAYLOADS_INI_USER_PATH, content);
    }

    const std::string entryLine = "/data/payloads/morylepad.bin = 1";
    const std::string legacyEntry = "/user/data/payloads/morylepad.bin";

    if (!found || content.empty()) {
        // File does not exist yet; create it with default [AutoRun] section
        std::string newIni = "[AutoRun]\n" + entryLine + "\n";
        bool w1 = write_text_file(PAYLOADS_INI_PATH, newIni);
        bool w2 = write_text_file(PAYLOADS_INI_USER_PATH, newIni);
        return (w1 || w2);
    }

    bool modified = false;

    // Migrate legacy /user/data/payloads/morylepad.bin to canonical /data/payloads/morylepad.bin
    size_t legacyPos = content.find(legacyEntry);
    if (legacyPos != std::string::npos) {
        content.replace(legacyPos, legacyEntry.length(), "/data/payloads/morylepad.bin");
        modified = true;
    }

    // Remove obsolete xbox_controller.bin, onefamily.bin, and morylefamily.bin autorun lines to prevent duplicate daemons
    const char* obsoletePayloads[3] = { "xbox_controller.bin", "onefamily.bin", "morylefamily.bin" };
    for (int p = 0; p < 3; p++) {
        size_t xpos = 0;
        while ((xpos = content.find(obsoletePayloads[p])) != std::string::npos) {
            size_t lineStart = content.rfind('\n', xpos);
            if (lineStart == std::string::npos) lineStart = 0;
            else lineStart++;
            size_t lineEnd = content.find('\n', xpos);
            if (lineEnd == std::string::npos) {
                content.erase(lineStart);
            } else {
                content.erase(lineStart, lineEnd - lineStart + 1);
            }
            modified = true;
        }
    }

    // Ensure morylepad.bin is present in [AutoRun]
    if (content.find("morylepad.bin") == std::string::npos) {
        // Find [AutoRun] section (case-insensitive)
        std::string lower = content;
        for (size_t i = 0; i < lower.size(); i++) {
            lower[i] = (char)::tolower((unsigned char)lower[i]);
        }

        size_t pos = lower.find("[autorun]");
        if (pos != std::string::npos) {
            // Insert right after the [AutoRun] line
            size_t eol = content.find('\n', pos);
            if (eol == std::string::npos) {
                content += "\n" + entryLine + "\n";
            } else {
                content.insert(eol + 1, entryLine + "\n");
            }
        } else {
            // Section not present; append to end
            if (!content.empty() && content.back() != '\n') {
                content += "\n";
            }
            content += "\n[AutoRun]\n" + entryLine + "\n";
        }
        modified = true;
    }

    if (modified) {
        bool w1 = write_text_file(PAYLOADS_INI_PATH, content);
        bool w2 = write_text_file(PAYLOADS_INI_USER_PATH, content);
        return (w1 || w2);
    }
    return true;
}

bool Installer::isPayloadUpToDate() {
    // 1. Locate bundled payload
    const char* bundled_path = NULL;
    if (file_exists(BUNDLED_PAYLOAD_PATH)) {
        bundled_path = BUNDLED_PAYLOAD_PATH;
    } else if (file_exists(BUNDLED_PAYLOAD_FALLBACK)) {
        bundled_path = BUNDLED_PAYLOAD_FALLBACK;
    }
    if (!bundled_path) return false;

    // 2. Locate installed target payload
    const char* target_path = NULL;
    if (file_exists(TARGET_PAYLOAD_PATH)) {
        target_path = TARGET_PAYLOAD_PATH;
    } else if (file_exists(TARGET_USER_PAYLOAD_PATH)) {
        target_path = TARGET_USER_PAYLOAD_PATH;
    }
    if (!target_path) return false;

    // 3. Open both and compare file sizes
    int fd_b = sceKernelOpen(bundled_path, O_RDONLY, 0);
    if (fd_b < 0) return false;
    off_t bundled_sz = sceKernelLseek(fd_b, 0, SEEK_END);
    sceKernelLseek(fd_b, 0, SEEK_SET);

    int fd_t = sceKernelOpen(target_path, O_RDONLY, 0);
    if (fd_t < 0) {
        sceKernelClose(fd_b);
        return false;
    }
    off_t target_sz = sceKernelLseek(fd_t, 0, SEEK_END);
    sceKernelLseek(fd_t, 0, SEEK_SET);

    if (bundled_sz <= 0 || target_sz <= 0 || bundled_sz != target_sz) {
        sceKernelClose(fd_b);
        sceKernelClose(fd_t);
        return false;
    }

    // 4. Compare contents in 8 KB chunks
    uint8_t buf_b[8192];
    uint8_t buf_t[8192];
    bool match = true;
    off_t remaining = bundled_sz;

    while (remaining > 0) {
        size_t chunk = (remaining > (off_t)sizeof(buf_b)) ? sizeof(buf_b) : (size_t)remaining;
        ssize_t rb = sceKernelRead(fd_b, buf_b, chunk);
        ssize_t rt = sceKernelRead(fd_t, buf_t, chunk);
        if (rb != (ssize_t)chunk || rt != (ssize_t)chunk || memcmp(buf_b, buf_t, chunk) != 0) {
            match = false;
            break;
        }
        remaining -= chunk;
    }

    sceKernelClose(fd_b);
    sceKernelClose(fd_t);
    return match;
}

bool Installer::isInstalled() {
    // 1. Target payload must exist
    bool binExists = file_exists(TARGET_PAYLOAD_PATH) || file_exists(TARGET_USER_PAYLOAD_PATH);
    if (!binExists) return false;

    // 2. payloads.ini must exist, mention morylepad.bin, and not still reference older binaries
    std::string content;
    bool iniExists = read_text_file(PAYLOADS_INI_PATH, content);
    if (!iniExists) {
        iniExists = read_text_file(PAYLOADS_INI_USER_PATH, content);
    }
    if (!iniExists) return false;

    bool hasActiveMoryle = false;
    bool hasObsolete = false;
    size_t pos = 0;
    while (pos < content.size()) {
        size_t eol = content.find('\n', pos);
        std::string ln = (eol == std::string::npos) ? content.substr(pos) : content.substr(pos, eol - pos);
        pos = (eol == std::string::npos) ? content.size() : (eol + 1);
        size_t first = ln.find_first_not_of(" \t\r");
        if (first == std::string::npos || ln[first] == '#' || ln[first] == ';') continue;
        if (ln.find("morylepad.bin") != std::string::npos) hasActiveMoryle = true;
        if (ln.find("onefamily.bin") != std::string::npos ||
            ln.find("morylefamily.bin") != std::string::npos ||
            ln.find("xbox_controller.bin") != std::string::npos) {
            hasObsolete = true;
        }
    }
    if (!hasActiveMoryle || hasObsolete) {
        return false;
    }

    // Migrate legacy /user/data/payloads entry to /data/payloads in-place if needed
    if (content.find("/user/data/payloads/morylepad.bin") != std::string::npos) {
        update_payloads_ini();
    }

    return true;
}

#include "factory_profiles.h"

static void upgrade_ini_file_if_needed(const char* path) {
    std::string content;
    if (!read_text_file(path, content) || content.empty()) {
        return;
    }

    std::string lower = content;
    for (size_t i = 0; i < lower.size(); i++) {
        lower[i] = (char)::tolower((unsigned char)lower[i]);
    }

    // Check if [Rumble] section or rumble key is already present
    if (lower.find("[rumble]") != std::string::npos ||
        lower.find("\nrumble ") != std::string::npos ||
        lower.find("\nrumble=") != std::string::npos ||
        lower.find("\nrumble_report") != std::string::npos) {
        return;
    }

    if (content.back() != '\n') {
        content += "\n";
    }
    content += "\n[Rumble]\n"
               "# Presets: auto, logitech, dragonrise, greenasia, betop, shanwan, 8bitdo, dinput05, none (or hex e.g. 05 L R 00 00)\n"
               "rumble = auto\n";
    write_text_file(path, content);
}

static void upgrade_existing_profiles_in_dir(const char* dir_path) {
    int dfd = sceKernelOpen(dir_path, O_RDONLY, 0);
    if (dfd < 0) return;

    char dent_buf[2048];
    int nread = 0;
    while ((nread = sceKernelGetdents(dfd, dent_buf, sizeof(dent_buf))) > 0) {
        int pos = 0;
        while (pos < nread) {
            struct dirent* d = (struct dirent*)(dent_buf + pos);
            if (d->d_reclen == 0) break;
            const char* name = d->d_name;
            size_t nlen = strlen(name);
            if (nlen > 4 && strcasecmp(name + nlen - 4, ".ini") == 0) {
                char full_path[256];
                snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, name);
                upgrade_ini_file_if_needed(full_path);
            }
            pos += d->d_reclen;
        }
    }
    sceKernelClose(dfd);
}

static void install_controller_profiles() {
    for (size_t i = 0; i < sizeof(k_factory_profiles) / sizeof(k_factory_profiles[0]); i++) {
        char path[128];
        snprintf(path, sizeof(path), "/data/morylepad/controllers/%s", k_factory_profiles[i].filename);
        if (!file_exists(path)) {
            write_text_file(path, k_factory_profiles[i].content);
        } else {
            upgrade_ini_file_if_needed(path);
        }

        snprintf(path, sizeof(path), "/user/data/morylepad/controllers/%s", k_factory_profiles[i].filename);
        if (!file_exists(path)) {
            write_text_file(path, k_factory_profiles[i].content);
        } else {
            upgrade_ini_file_if_needed(path);
        }
    }

    // Also upgrade any user-created <VID>_<PID>.ini profiles in the directories
    upgrade_existing_profiles_in_dir("/data/morylepad/controllers");
    upgrade_existing_profiles_in_dir("/user/data/morylepad/controllers");
}

InstallResult Installer::runInstallation(bool isUpdate) {
    InstallResult res;
    res.isUpdate = isUpdate;

    // 1. Ensure target directory tree
    mkdir("/data", 0777);
    mkdir("/data/payloads", 0777);
    mkdir("/data/GoldHEN", 0777);
    mkdir("/data/morylepad", 0777);
    mkdir("/data/morylepad/controllers", 0777);
    mkdir("/user", 0777);
    mkdir("/user/data", 0777);
    mkdir("/user/data/payloads", 0777);
    mkdir("/user/data/GoldHEN", 0777);
    mkdir("/user/data/morylepad", 0777);
    mkdir("/user/data/morylepad/controllers", 0777);

    // 2. Read bundled payload from PKG
    std::vector<uint8_t> payloadData;
    bool readOk = read_entire_file(BUNDLED_PAYLOAD_PATH, payloadData);
    if (!readOk) {
        readOk = read_entire_file(BUNDLED_PAYLOAD_FALLBACK, payloadData);
    }

    if (!readOk || payloadData.empty()) {
        res.detailMessage = "Could not locate bundled morylepad.bin in /app0/assets/payload/";
        return res;
    }

    // 3. Write payload to destination (overwriting existing file with latest version)
    sceKernelUnlink(TARGET_PAYLOAD_PATH);
    sceKernelUnlink(TARGET_USER_PAYLOAD_PATH);
    bool write1 = write_binary_file(TARGET_PAYLOAD_PATH, payloadData.data(), payloadData.size());
    bool write2 = write_binary_file(TARGET_USER_PAYLOAD_PATH, payloadData.data(), payloadData.size());
    res.payloadCopied = (write1 || write2);
    if (!res.payloadCopied) {
        res.detailMessage = "Failed to write payload to /data/payloads/morylepad.bin";
        return res;
    }

    // 4. Migrate or initialize configuration file with user preferences preserved
    ConfigManager cfgMgr;
    cfgMgr.load();
    cfgMgr.save();

    // Install default generic controller profiles in /data/morylepad/controllers/
    install_controller_profiles();

    // Controller pictures for the daemon's notifications (daemon_notify_icon).
    {
        static const char* kKinds[] = { "buzz", "ps5", "ps4", "xbox", "switch" };
        mkdir("/data/morylepad/icons", 0777);
        for (size_t k = 0; k < sizeof(kKinds) / sizeof(kKinds[0]); k++) {
            char src[128], dst[128];
            snprintf(src, sizeof(src), "/app0/assets/icons/notify_%s.png", kKinds[k]);
            snprintf(dst, sizeof(dst), "/data/morylepad/icons/notify_%s.png", kKinds[k]);
            std::vector<uint8_t> png;
            if (read_entire_file(src, png) && !png.empty()) {
                write_binary_file(dst, png.data(), png.size());
            }
        }
    }

    // Clean up legacy OneFamily / MoryleFamily / Xbox files and orphan binaries if present
    sceKernelUnlink("/data/payloads/morylefamily.bin");
    sceKernelUnlink("/user/data/payloads/morylefamily.bin");
    sceKernelUnlink("/data/payloads/onefamily.bin");
    sceKernelUnlink("/user/data/payloads/onefamily.bin");
    sceKernelUnlink("/data/payloads/xbox_controller.bin");
    sceKernelUnlink("/user/data/payloads/xbox_controller.bin");
    sceKernelUnlink(LEGACY_INI_FILE_PATH);      // /data/GoldHEN/onefamily.ini
    sceKernelUnlink(OLD_LEGACY_INI_FILE_PATH);  // /data/GoldHEN/xbox_controller.ini
    sceKernelUnlink("/user/data/GoldHEN/onefamily.ini");
    sceKernelUnlink("/user/data/GoldHEN/xbox_controller.ini");
    sceKernelUnlink("/data/GoldHEN/onefamily.log");
    sceKernelUnlink("/data/GoldHEN/xbox_controller.log");
    sceKernelUnlink("/user/data/GoldHEN/onefamily.log");
    sceKernelUnlink("/user/data/GoldHEN/xbox_controller.log");
    sceKernelUnlink("/data/GoldHEN/onefamily.vibe");
    sceKernelUnlink("/user/data/GoldHEN/onefamily.vibe");
    sceKernelUnlink("/data/morylepad/morylepad.status");
    sceKernelUnlink("/data/onefamily/onefamily.status");
    sceKernelUnlink("/data/morylefamily/morylefamily.status");
    rmdir("/data/onefamily/maps");
    rmdir("/user/data/onefamily/maps");
    res.configCreated = true;

    // 5. Update /data/GoldHEN/payloads.ini for permanent autoboot (checked and skipped if already present)
    res.autobootConfigured = update_payloads_ini();
    if (!res.autobootConfigured) {
        res.detailMessage = "Failed to configure /data/GoldHEN/payloads.ini";
        return res;
    }

    return res;
}
