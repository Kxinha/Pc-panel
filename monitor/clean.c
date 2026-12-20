#define _GNU_SOURCE
#include "data.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* Only named, private, regular files. Keep the monitor's open log descriptor
   usable, the live alerts/lock, fan control and preferences intact. */
static bool clear_file(const char *root, const char *name, bool truncate_log) {
    char path[PATH_MAX];
    if (!root || *root != '/' || snprintf(path, sizeof path, "%s/pc-panel", root) >= (int)sizeof path)
        return false;
    int dir = open(path, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return errno == ENOENT;
    struct stat st;
    bool ok = false;
    if (fstat(dir, &st) == 0 && st.st_uid == getuid() && !(st.st_mode & 0022)) {
        int fd = openat(dir, name, O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | (truncate_log ? O_WRONLY : O_PATH));
        if (fd < 0) ok = errno == ENOENT;
        else {
            if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid() && st.st_nlink == 1)
                ok = (truncate_log ? ftruncate(fd, 0) : unlinkat(dir, name, 0)) == 0;
            close(fd);
        }
    }
    close(dir);
    return ok;
}

bool clean_panel_files(void) {
    const char *run = getenv("XDG_RUNTIME_DIR"), *cache = getenv("XDG_CACHE_HOME");
    char fallback[PATH_MAX];
    if (!cache || *cache != '/') {
        const char *home = getenv("HOME");
        if (!home || snprintf(fallback, sizeof fallback, "%s/.cache", home) >= (int)sizeof fallback) return false;
        cache = fallback;
    }
    if (!run || *run != '/') run = "/tmp";
    bool ok = clear_file(run, "monitor.log", true);
    if (!clear_file(run, "monitor.log.admin", true)) ok = false;
    if (!clear_file(cache, "update-check", false)) ok = false;
    return ok;
}
