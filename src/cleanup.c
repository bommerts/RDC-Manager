/*
 * RDC Manager - the screen cache, the taskbar jump list, and checking
 * whether Remote Desktop Connection is running.
 */
#include "rdcm.h"

typedef void (*FileFn)(const wchar_t *path, const WIN32_FIND_DATAW *fd, void *ctx);

/* Only the numbered bitmap cache files belong to this cleanup operation. */
static BOOL cache_file(const wchar_t *name)
{
    BOOL legacy = str_istarts(name, L"bcache");
    const wchar_t *p;
    size_t digits;

    if (!legacy && !str_istarts(name, L"Cache")) return FALSE;
    p = name + (legacy ? 6 : 5);
    digits = wcsspn(p, L"0123456789");
    return digits && str_ieq(p + digits, legacy ? L".bmc" : L".bin");
}

static BOOL for_each_cache_file(FileFn fn, void *ctx)
{
    wchar_t pattern[PATH_CCH], path[PATH_CCH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    DWORD attrs;
    BOOL ok = TRUE;

    if (!path_join(pattern, ARRAY_LEN(pattern), g_env.cacheDir, L"*")) return FALSE;
    attrs = GetFileAttributesW(g_env.cacheDir);
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return FALSE;
    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (!cache_file(fd.cFileName)) continue;
        if (!path_join(path, ARRAY_LEN(path), g_env.cacheDir, fd.cFileName)) {
            ok = FALSE;
            continue;
        }
        fn(path, &fd, ctx);
    } while (FindNextFileW(h, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) ok = FALSE;
    FindClose(h);
    return ok;
}

static void stat_fn(const wchar_t *path, const WIN32_FIND_DATAW *fd, void *ctx)
{
    DirStat *st = (DirStat *)ctx;
    (void)path;
    st->files++;
    st->bytes += ((ULONGLONG)fd->nFileSizeHigh << 32) | fd->nFileSizeLow;
}

/* Counts the files mstsc keeps in its screen (bitmap) cache. */
BOOL Cache_Stat(DirStat *st)
{
    st->files = 0;
    st->bytes = 0;
    return for_each_cache_file(stat_fn, st);
}

typedef struct ClearCtx { int deleted, failed; } ClearCtx;

static void clear_fn(const wchar_t *path, const WIN32_FIND_DATAW *fd, void *ctx)
{
    ClearCtx *c = (ClearCtx *)ctx;
    BOOL cleared = (fd->dwFileAttributes & FILE_ATTRIBUTE_READONLY) &&
                   SetFileAttributesW(path, fd->dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
    if (DeleteFileW(path)) c->deleted++;
    else {
        if (cleared) SetFileAttributesW(path, fd->dwFileAttributes);
        c->failed++;
    }
}

/* Deletes the cache files. Files held open by a live session are counted as failed. */
void Cache_Clear(int *deleted, int *failed)
{
    ClearCtx c = { 0, 0 };
    if (!for_each_cache_file(clear_fn, &c)) c.failed++;
    if (deleted) *deleted = c.deleted;
    if (failed) *failed = c.failed;
}

BOOL Jump_Stat(ULONGLONG *bytes)
{
    ULONGLONG a = 0, b = 0;
    BOOL hasA = g_env.jumpAuto[0] && file_size(g_env.jumpAuto, &a);
    BOOL hasB = g_env.jumpCustom[0] && file_size(g_env.jumpCustom, &b);
    if (bytes) *bytes = (hasA ? a : 0) + (hasB ? b : 0);
    return hasA || hasB;
}

static BOOL delete_if_present(const wchar_t *path)
{
    if (!path[0]) return FALSE;
    if (DeleteFileW(path)) return TRUE;
    return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
}

/* Removes the "recent" list shown when right-clicking Remote Desktop Connection on the taskbar. */
BOOL Jump_Clear(void)
{
    BOOL autoOk = delete_if_present(g_env.jumpAuto);
    BOOL customOk = delete_if_present(g_env.jumpCustom);
    return autoOk && customOk;
}

/* Sends a file to the Recycle Bin. */
BOOL File_Recycle(const wchar_t *path)
{
    wchar_t from[PATH_CCH + 2];
    SHFILEOPSTRUCTW op;
    size_t len = wcslen(path);

    if (len + 2 > ARRAY_LEN(from) || !file_exists(path)) return FALSE;
    if (g_env.sandbox) return DeleteFileW(path);    /* demo data stays out of the real Recycle Bin */
    ZeroMemory(from, sizeof(from));             /* the path list must end with two NULs */
    memcpy(from, path, len * sizeof(wchar_t));

    ZeroMemory(&op, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

BOOL Mstsc_IsRunning(void)
{
    PROCESSENTRY32W pe;
    BOOL found = FALSE;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);

    if (snap == INVALID_HANDLE_VALUE) return FALSE;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (str_ieq(pe.szExeFile, L"mstsc.exe")) {
                found = TRUE;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}
