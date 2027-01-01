/* Return the filesystem birth time, never Unix metadata change time. */
#ifndef _WIN32
#define _GNU_SOURCE
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <stdint.h>
#include <stdlib.h>

int64_t bv_birth(const uint8_t *name, size_t len) {
    if (!len || len > 131072) return 0;
#ifdef _WIN32
    wchar_t *path = calloc(len + 1, sizeof(wchar_t));
    if (!path) return 0;
    WIN32_FILE_ATTRIBUTE_DATA data;
    int ok = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                  (const char *)name, (int)len, path, (int)len)
             && GetFileAttributesExW(path, GetFileExInfoStandard, &data);
    free(path);
    if (!ok || (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    uint64_t ticks = ((uint64_t)data.ftCreationTime.dwHighDateTime << 32)
                   | data.ftCreationTime.dwLowDateTime;
    if (ticks < 24211015631452242ULL || ticks > 208678456368547758ULL) return 0;
    return ((int64_t)ticks - 116444736000000000LL) * 100;
#else
    char *path = malloc(len + 1);
    if (!path) return 0;
    memcpy(path, name, len);
    path[len] = 0;
    int64_t seconds = 0;
#ifdef __APPLE__
    struct stat info;
    if (!lstat(path, &info) && S_ISREG(info.st_mode)) seconds = info.st_birthtimespec.tv_sec;
#elif defined(__linux__) && defined(STATX_BTIME)
    struct statx info;
    if (!statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_BTIME | STATX_TYPE, &info)
        && (info.stx_mask & STATX_BTIME) && S_ISREG(info.stx_mode)) seconds = info.stx_btime.tv_sec;
#endif
    free(path);
    if (seconds < -9223372036LL || seconds > 9223372036LL) return 0;
    return seconds * 1000000000LL;
#endif
}
