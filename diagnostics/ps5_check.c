/* ProsperoTorrent-check.elf: finds out why ProsperoTorrent does not start.
 *
 * A payload that needs a system function the firmware lacks is ended by the SDK's
 * start-up code before main(), and the only trace is a line in the kernel log. This
 * program looks up everything ProsperoTorrent.elf imports, then watches the kernel log
 * while the user starts ProsperoTorrent. It changes nothing except its own report. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check_imports.h" /* generated from ProsperoTorrent.elf: k_libs, k_imports */

#ifndef KLOG
#define KLOG "/dev/klog"
#define DATA "/data"
#define WATCH_SECONDS 90
#endif

int sceKernelSendNotificationRequest(int, void *, size_t, int);
uint32_t kernel_get_fw_version(void);

/* used by the program when present, not needed to start */
static const char *const k_optional[][2] = {
    {"libSceUserService.sprx", "sceUserServiceInitialize"},
    {"libSceSystemService.sprx", "sceSystemServiceLaunchWebBrowser"},
    {"libSceSystemService.sprx", "sceSystemServicePowerTick"},
    {"libSceAppInstUtil.sprx", "sceAppInstUtilInitialize"},
    {"libSceAppInstUtil.sprx", "sceAppInstUtilAppInstallTitleDir"},
    {"libSceAppInstUtil.sprx", "sceAppInstUtilAppInstallAll"},
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static int out[9], outs;

static void say(const char *s)
{
    for (int i = 0; i < outs; i++) {
        if (write(out[i], s, strlen(s)) < 0 || write(out[i], "\n", 1) < 0) continue;
        fsync(out[i]);
    }
}

static void notify(const char *s)
{
    struct { char head[45], text[3075]; } r;
    memset(&r, 0, sizeof(r));
    snprintf(r.text, sizeof(r.text), "PT check: %s", s);
    sceKernelSendNotificationRequest(0, &r, sizeof(r), 0);
}

static void open_reports(void)
{
    char dir[64], path[128];
    struct statfs fs;
    mkdir(DATA "/ProsperoTorrent", 0755);
    if ((out[outs] = open(DATA "/ProsperoTorrent/check.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) outs++;
    for (int i = 0; i < 8; i++) {
        snprintf(dir, sizeof(dir), "/mnt/usb%d", i);
        /* without a drive this is a plain directory on the system partition */
        if (statfs(dir, &fs) != 0 || strcmp(fs.f_mntonname, dir) != 0) continue;
        snprintf(path, sizeof(path), "%s/ProsperoTorrent-check.txt", dir);
        if ((out[outs] = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) outs++;
    }
}

static int check_imports(char *first, size_t size)
{
    void *lib[COUNT(k_libs)];
    char line[256];
    int bad = 0;
    for (size_t i = 0; i < COUNT(k_libs); i++) {
        if (!(lib[i] = dlopen(k_libs[i], RTLD_LAZY))) {
            snprintf(line, sizeof(line), "MISSING library %s", k_libs[i]);
            say(line);
            if (!bad++) snprintf(first, size, "%s", k_libs[i]);
        }
    }
    for (size_t i = 0; i < COUNT(k_imports); i++) {
        void *p = dlsym(RTLD_DEFAULT, k_imports[i]);
        for (size_t j = 0; !p && j < COUNT(k_libs); j++)
            if (lib[j]) p = dlsym(lib[j], k_imports[i]);
        if (p) continue;
        snprintf(line, sizeof(line), "MISSING function %s", k_imports[i]);
        say(line);
        if (!bad++) snprintf(first, size, "%s", k_imports[i]);
    }
    for (size_t i = 0; i < COUNT(k_optional); i++) {
        void *l = dlopen(k_optional[i][0], RTLD_LAZY);
        if (l && dlsym(l, k_optional[i][1])) continue;
        snprintf(line, sizeof(line), "optional, absent: %s in %s", k_optional[i][1], k_optional[i][0]);
        say(line);
    }
    return bad;
}

static int interesting(const char *s)
{
    static const char *const words[] = {"payload.elf", "ProsperoTorrent", "elfldr", "nable to ", "Unsupported ",
                                        "Unknown kernel", "sceSysmoduleLoad", "sceKernelLoadStart", "atal signal", "SIG", "# "};
    for (size_t i = 0; i < COUNT(words); i++)
        if (strstr(s, words[i])) return 1;
    return 0;
}

static int alarming(const char *s) { return strstr(s, "nable to ") || strstr(s, "atal signal") || strstr(s, "# signal"); }

/* Returns how many alarming lines appeared. */
static int watch(int fd)
{
    char buf[2048], line[512];
    size_t len = 0;
    int kept = 0, shown = 0;
    for (int tick = 0; tick < WATCH_SECONDS * 20; tick++) {
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            for (ssize_t i = 0; i < n; i++) {
                if (buf[i] != '\n' && buf[i] != 0 && len < sizeof(line) - 1) { line[len++] = buf[i]; continue; }
                line[len] = 0;
                len = 0;
                if (!interesting(line) || kept >= 400) continue;
                kept++;
                say(line);
                if (alarming(line) && shown++ < 3) notify(line);
            }
        }
        usleep(50000);
    }
    return shown;
}

int main(void)
{
    char text[256], first[128] = "";
    uint32_t fw = kernel_get_fw_version();
    open_reports();
    snprintf(text, sizeof(text), "ProsperoTorrent check, firmware %x.%02x, %d imports", (fw >> 24) & 0xff, (fw >> 16) & 0xff, (int)COUNT(k_imports));
    say(text);
    if (!outs) notify("cannot write to /data or USB");

    int bad = check_imports(first, sizeof(first));
    if (bad) {
        snprintf(text, sizeof(text), "%d system parts missing, first: %s", bad, first);
        say(text);
        notify(text);
    } else {
        say("all required system functions found");
    }

    int fd = open(KLOG, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        snprintf(text, sizeof(text), "cannot read the kernel log (error %d). Report saved", errno);
        say(text);
        notify(text);
        return 0;
    }
    while (read(fd, text, sizeof(text)) > 0) {} /* only what happens from now on */
    snprintf(text, sizeof(text), "%s. Now start ProsperoTorrent, watching for %d seconds", bad ? "problems found" : "functions OK", WATCH_SECONDS);
    say("--- kernel log ---");
    notify(text);
    int events = watch(fd);
    close(fd);
    snprintf(text, sizeof(text), "finished, %d errors in the log. Report: check.txt", events);
    say(text);
    notify(text);
    return 0;
}
