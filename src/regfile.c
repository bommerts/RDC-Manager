/*
 * RDC Manager - .reg export/import and the backup folder.
 *
 * Backups are ordinary "Windows Registry Editor Version 5.00" files, so they
 * can be inspected in Notepad or merged by double-clicking even without this
 * app. The importer only ever writes below the Terminal Server Client key.
 */
#include "rdcm.h"

#define REG_HEADER    L"Windows Registry Editor Version 5.00"
#define KEY_PREFIX    L"HKEY_CURRENT_USER\\" TSC_CANON
#define AUTO_KEEP     100                    /* per file type and automatic backup kind */
#define REG_PATH_CCH  900
#define REG_MAX_DEPTH 32
#define REG_MAX_CHARS (FILE_LIMIT / sizeof(wchar_t))

/* --------------------------------------------------------------- export */

static int __cdecl name_cmp(const void *a, const void *b)
{
    const wchar_t *x = *(const wchar_t *const *)a, *y = *(const wchar_t *const *)b;
    int r = CompareStringOrdinal(x, -1, y, -1, TRUE);
    return r == CSTR_LESS_THAN ? -1 : r == CSTR_GREATER_THAN ? 1 : 0;
}

static void write_quoted(WStr *out, const wchar_t *s, size_t n)
{
    size_t i;
    ws_putc(out, L'"');
    for (i = 0; i < n; i++) {
        if (s[i] == L'\\' || s[i] == L'"') ws_putc(out, L'\\');
        ws_putc(out, s[i]);
    }
    ws_putc(out, L'"');
}

static void write_hex(WStr *out, const BYTE *data, DWORD cb)
{
    static const wchar_t digits[] = L"0123456789abcdef";
    DWORD i;
    for (i = 0; i < cb; i++) {
        ws_putc(out, digits[data[i] >> 4]);
        ws_putc(out, digits[data[i] & 15]);
        if (i + 1 < cb) {
            ws_putc(out, L',');
            if ((i + 1) % 25 == 0) ws_append(out, L"\\\r\n  ");
        }
    }
}

/* A string can be written in quotes only if it is well formed and has no control characters. */
static BOOL sz_is_plain(const BYTE *data, DWORD cb, size_t *len)
{
    const wchar_t *s = (const wchar_t *)data;
    size_t n = cb / sizeof(wchar_t), i;

    if (cb == 0 || cb % sizeof(wchar_t) || s[n - 1] != 0) return FALSE;
    for (i = 0; i < n - 1; i++)
        if (s[i] < 0x20) return FALSE;
    *len = n - 1;
    return TRUE;
}

static BOOL write_value(WStr *out, const wchar_t *name, DWORD type, const BYTE *data, DWORD cb)
{
    size_t len = 0;

    if (name[0]) write_quoted(out, name, wcslen(name));
    else ws_putc(out, L'@');
    ws_putc(out, L'=');

    if (type == REG_SZ && sz_is_plain(data, cb, &len)) {
        if (out->len + len > REG_MAX_CHARS) return FALSE;
        write_quoted(out, (const wchar_t *)data, len);
    } else if (type == REG_DWORD && cb == sizeof(DWORD)) {
        DWORD v;
        memcpy(&v, data, sizeof(v));
        ws_appendf(out, L"dword:%08x", v);
    } else {
        /* Include wrapped lines in the size check before expanding binary data. */
        if (cb && out->len + 3u * cb - 1 + 5u * ((cb - 1) / 25) > REG_MAX_CHARS) return FALSE;
        if (type == REG_BINARY) ws_append(out, L"hex:");
        else ws_appendf(out, L"hex(%x):", type);
        write_hex(out, data, cb);
    }
    ws_append(out, L"\r\n");
    return out->len <= REG_MAX_CHARS;
}

/* Collects value names (values = TRUE) or subkey names of a key, sorted. */
static wchar_t **list_names(HKEY k, BOOL values, int *count, BOOL *ok)
{
    wchar_t **v = NULL;
    wchar_t *name = (wchar_t *)xalloc(16384 * sizeof(wchar_t));
    int n = 0, cap = 0;
    size_t chars = 0;
    DWORD i;

    for (i = 0;; i++) {
        DWORD cch = 16384;
        LSTATUS s = values
            ? RegEnumValueW(k, i, name, &cch, NULL, NULL, NULL, NULL)
            : RegEnumKeyExW(k, i, name, &cch, NULL, NULL, NULL, NULL);
        if (s == ERROR_NO_MORE_ITEMS) break;
        /* A line break in a name would create extra lines in a .reg file. */
        if (s != ERROR_SUCCESS || wcslen(name) != cch || wcspbrk(name, L"\r\n") ||
            (chars += cch + 1) > REG_MAX_CHARS) {
            *ok = FALSE;
            break;
        }
        if (n == cap) {
            cap = cap ? 2 * cap : 16;
            v = (wchar_t **)xrealloc(v, (size_t)cap * sizeof(wchar_t *));
        }
        v[n++] = xwcsdup(name);
    }
    free(name);
    if (n > 1) qsort(v, (size_t)n, sizeof(wchar_t *), name_cmp);
    *count = n;
    return v;
}

static void free_names(wchar_t **v, int n)
{
    int i;
    for (i = 0; i < n; i++) free(v[i]);
    free(v);
}

static BOOL export_key(WStr *out, HKEY k, const wchar_t *canonPath, int depth)
{
    wchar_t **names;
    BOOL ok = TRUE;
    int n, i;

    if (depth > REG_MAX_DEPTH ||
        wcslen(g_env.regRoot) + wcslen(canonPath) - wcslen(TSC_CANON) >= REG_PATH_CCH)
        return FALSE;
    ws_append(out, L"[HKEY_CURRENT_USER\\");
    ws_append(out, canonPath);
    ws_append(out, L"]\r\n");

    names = list_names(k, TRUE, &n, &ok);
    for (i = 0; ok && i < n; i++) {
        DWORD type = 0, cb = 0;
        BYTE *data;
        if (RegQueryValueExW(k, names[i], NULL, &type, NULL, &cb) != ERROR_SUCCESS || cb > FILE_LIMIT) {
            ok = FALSE;
            break;
        }
        data = (BYTE *)xalloc((size_t)cb + 2);
        ok = RegQueryValueExW(k, names[i], NULL, &type, data, &cb) == ERROR_SUCCESS &&
             write_value(out, names[i], type, data, cb);
        free(data);
    }
    free_names(names, n);
    if (!ok) return FALSE;
    ws_append(out, L"\r\n");

    names = list_names(k, FALSE, &n, &ok);
    for (i = 0; ok && i < n; i++) {
        HKEY sk;
        WStr sub = { 0 };
        if (RegOpenKeyExW(k, names[i], 0, KEY_READ, &sk) != ERROR_SUCCESS) {
            ok = FALSE;
            break;
        }
        ws_append(&sub, canonPath);
        ws_putc(&sub, L'\\');
        ws_append(&sub, names[i]);
        ok = export_key(out, sk, sub.p, depth + 1);
        ws_free(&sub);
        RegCloseKey(sk);
    }
    free_names(names, n);
    return ok && out->len <= REG_MAX_CHARS;
}

/* A first-use snapshot must be distinguishable from a damaged, header-only file. */
static BOOL build_registry_file(WStr *out)
{
    HKEY k;
    LSTATUS s = Reg_OpenSub(NULL, KEY_READ, FALSE, &k);
    BOOL ok;

    ws_append(out, L"\xFEFF" REG_HEADER L"\r\n\r\n");
    if (s == ERROR_FILE_NOT_FOUND || s == ERROR_PATH_NOT_FOUND) {
        ws_append(out, L"[" KEY_PREFIX L"]\r\n\r\n");
        return TRUE;
    }
    if (s != ERROR_SUCCESS) return FALSE;
    ok = export_key(out, k, TSC_CANON, 0);
    RegCloseKey(k);
    return ok;
}

BOOL RegFile_Export(const wchar_t *path)
{
    WStr out = { 0 };
    BOOL ok = build_registry_file(&out) &&
              file_write_atomic(path, out.p, (DWORD)(out.len * sizeof(wchar_t)));
    ws_free(&out);
    return ok;
}

/* --------------------------------------------------------------- import */

typedef struct Parser {
    const wchar_t *p;       /* cursor into the file text */
    int  line;              /* physical line the cursor is on */
    int  start;             /* line number where the current logical line began */
    BOOL incomplete;
    WStr cur;               /* current logical line, continuations joined */
} Parser;

static BOOL is_blank(wchar_t c)
{
    return c == L' ' || c == L'\t';
}

/* Reads the next logical line. A trailing backslash joins the following line. */
static BOOL next_line(Parser *ps)
{
    BOOL first = TRUE;

    if (!*ps->p) return FALSE;
    ws_clear(&ps->cur);
    for (;;) {
        const wchar_t *s = ps->p, *e = s;
        BOOL cont;

        while (*e && *e != L'\n') e++;
        ps->p = *e ? e + 1 : e;
        ps->line++;
        if (first) ps->start = ps->line;

        while (e > s && (e[-1] == L'\r' || is_blank(e[-1]))) e--;
        if (!first)
            while (s < e && is_blank(*s)) s++;
        cont = e > s && e[-1] == L'\\';
        if (cont && (e - s < 2 || e[-2] != L',' || !*ps->p)) ps->incomplete = TRUE;
        if (cont) e--;
        ws_appendn(&ps->cur, s, (size_t)(e - s));
        first = FALSE;
        if (!cont || !*ps->p) break;
    }
    return TRUE;
}

/* Parses "text" with \\ and \" escapes. *pp must point at the opening quote. */
static BOOL parse_quoted(const wchar_t **pp, WStr *out)
{
    const wchar_t *p = *pp;

    if (*p != L'"') return FALSE;
    p++;
    ws_clear(out);
    for (;;) {
        wchar_t c = *p++;
        if (!c || c == L'\r') return FALSE;
        if (c == L'"') break;
        if (c == L'\\' && (*p == L'\\' || *p == L'"')) c = *p++;
        ws_putc(out, c);
    }
    *pp = p;
    return TRUE;
}

static int hex_val(wchar_t c)
{
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

/* Parses "aa,bb,cc". The caller frees *data. */
static BOOL parse_hex(const wchar_t *p, BYTE **data, DWORD *cb)
{
    BYTE *b = (BYTE *)xalloc(wcslen(p) / 2 + 2);
    DWORD n = 0;

    for (;;) {
        int hi, lo;
        while (is_blank(*p)) p++;
        if (!*p) break;
        hi = hex_val(p[0]);
        lo = hi < 0 ? -1 : hex_val(p[1]);
        if (lo < 0) {
            free(b);
            return FALSE;
        }
        b[n++] = (BYTE)((hi << 4) | lo);
        p += 2;
        while (is_blank(*p)) p++;
        if (*p == L',') {
            p++;
            while (is_blank(*p)) p++;
            if (!*p) {
                free(b);
                return FALSE;
            }
            continue;
        }
        if (!*p) break;
        free(b);
        return FALSE;
    }
    *data = b;
    *cb = n;
    return TRUE;
}

/* Reject invalid paths inside our section instead of silently dropping a key. */
static BOOL map_key(const wchar_t *suffix, wchar_t *out, size_t cch)
{
    const wchar_t *p = suffix;
    int depth = 0;

    while (*p) {
        size_t len;
        if (*p++ != L'\\' || ++depth > REG_MAX_DEPTH) return FALSE;
        len = wcscspn(p, L"\\\r");
        if (len == 0 || len > 255) return FALSE;
        p += len;
    }
    return SUCCEEDED(StringCchPrintfW(out, cch, L"%s%s", g_env.regRoot, suffix));
}

static BOOL fail_at(const Parser *ps, wchar_t *err, size_t cchErr, const wchar_t *what)
{
    if (err && cchErr)
        StringCchPrintfW(err, cchErr, L"Line %d: %s", ps->start, what);
    return FALSE;
}

/*
 * Parses the file. With apply = FALSE nothing is written, so the whole file
 * can be checked before anything is changed.
 */
static BOOL run_import(const wchar_t *text, BOOL apply, int *keys, int *values,
                       wchar_t *err, size_t cchErr)
{
    Parser ps = { 0 };
    WStr name = { 0 }, str = { 0 };
    HKEY cur = NULL;
    BOOL inKey = FALSE, sawHeader = FALSE, ok = TRUE;
    int nKeys = 0, nValues = 0;

    ps.p = text;
    while (ok && next_line(&ps)) {
        const wchar_t *p = ps.cur.p;
        if (ps.incomplete) {
            ok = fail_at(&ps, err, cchErr, L"the line continuation is incomplete.");
            break;
        }
        while (is_blank(*p)) p++;
        if (!*p || *p == L';') continue;

        if (!sawHeader) {
            if (wcscmp(p, REG_HEADER) != 0) {
                ok = fail_at(&ps, err, cchErr, L"this is not a version 5 registry file.");
                break;
            }
            sawHeader = TRUE;
            continue;
        }

        if (*p == L'[') {
            wchar_t mapped[REG_PATH_CCH];
            size_t prefixLen = ARRAY_LEN(KEY_PREFIX) - 1;
            wchar_t *end = wcsrchr(ps.cur.p, L']');

            if (cur) {
                RegCloseKey(cur);
                cur = NULL;
            }
            inKey = FALSE;
            if (!end || end[1]) {
                ok = fail_at(&ps, err, cchErr, L"the key name must end with a closing bracket.");
                break;
            }
            *end = 0;
            p++;
            if (*p == L'-') {
                ok = fail_at(&ps, err, cchErr, L"deleting keys is not supported.");
                break;
            }
            if (!str_istarts(p, KEY_PREFIX) || (p[prefixLen] && p[prefixLen] != L'\\'))
                continue;                                      /* outside our key: skip section */
            if (!map_key(p + prefixLen, mapped, ARRAY_LEN(mapped))) {
                ok = fail_at(&ps, err, cchErr, L"the registry key is invalid or too long.");
                break;
            }
            inKey = TRUE;
            nKeys++;
            if (apply &&
                RegCreateKeyExW(HKEY_CURRENT_USER, mapped, 0, NULL, 0, KEY_SET_VALUE, NULL, &cur, NULL)
                    != ERROR_SUCCESS) {
                cur = NULL;
                ok = fail_at(&ps, err, cchErr, L"couldn't create the registry key.");
            }
            continue;
        }

        if (!inKey) continue;

        /* value name */
        if (*p == L'@') {
            ws_clear(&name);
            p++;
        } else if (!parse_quoted(&p, &name) || name.len >= 16384) {
            ok = fail_at(&ps, err, cchErr, L"the value name is invalid or too long.");
            break;
        }
        while (is_blank(*p)) p++;
        if (*p != L'=') {
            ok = fail_at(&ps, err, cchErr, L"expected '=' after the value name.");
            break;
        }
        p++;
        while (is_blank(*p)) p++;

        /* value data */
        if (*p == L'-' && !p[1]) {
            if (apply) {
                LSTATUS s = RegDeleteValueW(cur, name.p);
                if (s != ERROR_SUCCESS && s != ERROR_FILE_NOT_FOUND)
                    ok = fail_at(&ps, err, cchErr, L"couldn't delete a registry value.");
            }
        } else if (*p == L'"') {
            if (!parse_quoted(&p, &str) || *p) {
                ok = fail_at(&ps, err, cchErr, L"text value isn't quoted correctly.");
                break;
            }
            if (apply &&
                RegSetValueExW(cur, name.p, 0, REG_SZ, (const BYTE *)str.p,
                               (DWORD)((str.len + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
                ok = fail_at(&ps, err, cchErr, L"couldn't write a registry value.");
            nValues++;
        } else if (str_istarts(p, L"dword:")) {
            DWORD v = 0;
            int digits = 0, h;
            p += 6;
            while ((h = hex_val(*p)) >= 0 && digits < 8) {
                v = (v << 4) | (DWORD)h;
                p++;
                digits++;
            }
            if (digits == 0 || *p) {
                ok = fail_at(&ps, err, cchErr, L"number value isn't valid.");
                break;
            }
            if (apply &&
                RegSetValueExW(cur, name.p, 0, REG_DWORD, (const BYTE *)&v, sizeof(v)) != ERROR_SUCCESS)
                ok = fail_at(&ps, err, cchErr, L"couldn't write a registry value.");
            nValues++;
        } else if (str_istarts(p, L"hex")) {
            DWORD type = REG_BINARY, cb = 0;
            BYTE *data = NULL;
            p += 3;
            if (*p == L'(') {
                int digits = 0, h;
                type = 0;
                p++;
                while ((h = hex_val(*p)) >= 0 && digits < 8) {
                    type = (type << 4) | (DWORD)h;
                    p++;
                    digits++;
                }
                if (digits == 0 || *p != L')') {
                    ok = fail_at(&ps, err, cchErr, L"value type isn't valid.");
                    break;
                }
                p++;
            }
            if (*p != L':' || !parse_hex(p + 1, &data, &cb)) {
                ok = fail_at(&ps, err, cchErr, L"binary value isn't valid.");
                break;
            }
            if (apply && RegSetValueExW(cur, name.p, 0, type, data, cb) != ERROR_SUCCESS)
                ok = fail_at(&ps, err, cchErr, L"couldn't write a registry value.");
            free(data);
            nValues++;
        } else {
            ok = fail_at(&ps, err, cchErr, L"unrecognised value.");
            break;
        }
    }

    if (ok && !sawHeader) {
        if (err && cchErr) StringCchCopyW(err, cchErr, L"The file is empty.");
        ok = FALSE;
    }
    if (cur) RegCloseKey(cur);
    ws_free(&ps.cur);
    ws_free(&name);
    ws_free(&str);
    if (keys) *keys = nKeys;
    if (values) *values = nValues;
    return ok;
}

/* Removes the parts of the registry this app manages, ready for a restore. */
static BOOL wipe_managed(void)
{
    return Reg_DeleteBranch(NULL, L"Servers") && Reg_DeleteBranch(NULL, L"LocalDevices") &&
           Mru_Write(NULL, 0);
}

static BOOL save_backup(const wchar_t *kind, BOOL rdp, const void *data, DWORD size,
                        const wchar_t *source);

/*
 * Imports a .reg file. With replaceManaged the dropdown list, Servers and
 * LocalDevices are cleared first so the result matches the file exactly.
 * The file is fully validated before anything is changed.
 */
BOOL RegFile_Import(const wchar_t *path, BOOL replaceManaged,
                    int *keys, int *values, wchar_t *err, size_t cchErr)
{
    BYTE *data = NULL;
    DWORD size = 0;
    wchar_t *text;
    int nKeys = 0;
    BOOL ok;

    if (err && cchErr) err[0] = 0;
    if (!file_read_all(path, &data, &size)) {
        if (err && cchErr) StringCchCopyW(err, cchErr, L"The file couldn't be read.");
        return FALSE;
    }
    text = text_decode(data, size, NULL);
    free(data);
    if (!text) {
        if (err && cchErr) StringCchCopyW(err, cchErr, L"The registry file contains damaged text.");
        return FALSE;
    }

    ok = run_import(text, FALSE, &nKeys, NULL, err, cchErr);
    if (ok && nKeys == 0) {
        if (err && cchErr)
            StringCchCopyW(err, cchErr, L"The file has no Remote Desktop settings in it.");
        ok = FALSE;
    }
    if (ok && replaceManaged) {
        WStr before = { 0 };
        if (!build_registry_file(&before) ||
            !save_backup(L"prerestore", FALSE, before.p, (DWORD)(before.len * sizeof(wchar_t)), path)) {
            if (err && cchErr)
                StringCchCopyW(err, cchErr, L"Couldn't back up the current settings. Nothing was changed.");
            ok = FALSE;
        } else {
            ok = wipe_managed() && run_import(text, TRUE, keys, values, err, cchErr);
            if (!ok) {
                /* Recover any removed values without deleting more on an access failure. */
                run_import(before.p + 1, TRUE, NULL, NULL, NULL, 0);
                if (err && cchErr)
                    StringCchCopyW(err, cchErr, L"Some settings may have changed. A copy of the previous "
                                                L"settings is in Backups under \"Before a restore\".");
            }
        }
        ws_free(&before);
    } else if (ok) {
        ok = run_import(text, TRUE, keys, values, err, cchErr);
    }
    free(text);
    return ok;
}

/* -------------------------------------------------------------- backups */

/* Only recognise our exact filename pattern for automatic pruning. */
static const wchar_t *backup_kind(const wchar_t *file, const wchar_t *ext)
{
    const wchar_t *kind, *p;
    static const wchar_t digits[] = L"0123456789";

    if (ext - file <= 16 || wcsspn(file, digits) != 8 || file[8] != L'-' ||
        wcsspn(file + 9, digits) != 6 || file[15] != L'-') return L"manual";
    p = file + 16;
    if (str_istarts(p, L"auto")) kind = L"auto";
    else if (str_istarts(p, L"prerestore")) kind = L"prerestore";
    else return L"manual";
    p += wcslen(kind);
    if (*p == L'-') {
        p++;
        if (p == ext || *p == L'0' || ext - p > 4 || (*p == L'1' && p + 1 == ext)) return L"manual";
        p += wcsspn(p, digits);
    }
    return p == ext ? kind : L"manual";
}

static int __cdecl backup_cmp(const void *a, const void *b)
{
    const BackupInfo *x = (const BackupInfo *)a, *y = (const BackupInfo *)b;
    int r = CompareFileTime(&y->time, &x->time);                /* newest first */
    if (r) return r;
    r = CompareStringOrdinal(y->file, -1, x->file, -1, TRUE);
    return r == CSTR_LESS_THAN ? -1 : r == CSTR_GREATER_THAN ? 1 : 0;
}

int Backup_List(BackupInfo **out)
{
    wchar_t pattern[PATH_CCH];
    WIN32_FIND_DATAW fd;
    BackupInfo *v = NULL;
    HANDLE h;
    int n = 0, cap = 0;

    *out = NULL;
    if (!path_join(pattern, ARRAY_LEN(pattern), g_env.backupDir, L"*")) return 0;
    h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        const wchar_t *ext = wcsrchr(fd.cFileName, L'.');
        BackupInfo *b;
        BOOL isRdp;
        size_t len = wcslen(fd.cFileName);

        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (!ext) continue;
        isRdp = str_ieq(ext, L".rdp");
        if (!isRdp && !str_ieq(ext, L".reg")) continue;
        if (len >= ARRAY_LEN(v->file)) continue;

        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            v = (BackupInfo *)xrealloc(v, (size_t)cap * sizeof(BackupInfo));
        }
        b = &v[n];
        ZeroMemory(b, sizeof(*b));
        if (!path_join(b->path, ARRAY_LEN(b->path), g_env.backupDir, fd.cFileName)) continue;
        n++;
        StringCchCopyW(b->file, ARRAY_LEN(b->file), fd.cFileName);
        b->isRdp = isRdp;
        b->time = fd.ftLastWriteTime;
        b->size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;

        StringCchCopyW(b->kind, ARRAY_LEN(b->kind), backup_kind(fd.cFileName, ext));
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    if (n > 1) qsort(v, (size_t)n, sizeof(BackupInfo), backup_cmp);
    *out = v;
    return n;
}

/* Keeps only the newest automatic backups so the folder can't grow forever. */
static void backup_prune(const wchar_t *kind, BOOL rdp, const wchar_t *created, const wchar_t *source)
{
    BackupInfo *v = NULL;
    int n = Backup_List(&v), i, count = 0;

    for (i = 0; i < n; i++)
        if (v[i].isRdp == rdp && str_ieq(v[i].kind, kind)) count++;
    for (i = n - 1; i >= 0 && count > AUTO_KEEP; i--) {
        if (v[i].isRdp != rdp || !str_ieq(v[i].kind, kind)) continue;
        if (str_ieq(v[i].path, created) || (source && str_ieq(v[i].path, source))) continue;
        /* A locked old file should not cost the user a newer recovery point. */
        DeleteFileW(v[i].path);
        count--;
    }
    free(v);
}

/* A second instance may claim the same timestamp. Never replace its backup. */
static BOOL save_backup(const wchar_t *kind, BOOL rdp, const void *data, DWORD size,
                        const wchar_t *source)
{
    SYSTEMTIME t;
    wchar_t stamp[64], leaf[100], path[PATH_CCH];
    const wchar_t *ext = rdp ? L"rdp" : L"reg";
    int n;

    if (!dir_ensure(g_env.backupDir)) return FALSE;
    GetLocalTime(&t);
    if (FAILED(StringCchPrintfW(stamp, ARRAY_LEN(stamp), L"%04d%02d%02d-%02d%02d%02d-%s",
                               t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, kind)))
        return FALSE;
    for (n = 1; n < 10000; n++) {
        DWORD error;
        if (n == 1) StringCchPrintfW(leaf, ARRAY_LEN(leaf), L"%s.%s", stamp, ext);
        else StringCchPrintfW(leaf, ARRAY_LEN(leaf), L"%s-%d.%s", stamp, n, ext);
        if (!path_join(path, ARRAY_LEN(path), g_env.backupDir, leaf)) return FALSE;
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) continue;
        if (file_write_new(path, data, size)) {
            if (str_ieq(kind, L"auto") || str_ieq(kind, L"prerestore"))
                backup_prune(kind, rdp, path, source);
            return TRUE;
        }
        error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) return FALSE;
    }
    return FALSE;
}

/* Saves the registry settings and/or Default.rdp into the backup folder. */
BOOL Backup_Create(const wchar_t *kind, BOOL reg, BOOL rdp)
{
    BOOL ok = TRUE;

    if (reg) {
        WStr out = { 0 };
        ok = build_registry_file(&out) &&
             save_backup(kind, FALSE, out.p, (DWORD)(out.len * sizeof(wchar_t)), NULL);
        ws_free(&out);
    }
    if (rdp && !file_missing(g_env.rdpPath)) {
        BYTE *data = NULL;
        DWORD size = 0;
        if (!file_read_all(g_env.rdpPath, &data, &size) || !save_backup(kind, TRUE, data, size, NULL))
            ok = FALSE;
        free(data);
    }
    return ok;
}

/* Call before every change to the registry: saves the current state as an automatic backup. */
BOOL Backup_BeforeRegChange(void)
{
    return Backup_Create(L"auto", TRUE, FALSE);
}

/* Call before every change to Default.rdp. */
BOOL Backup_BeforeRdpChange(void)
{
    return Backup_Create(L"auto", FALSE, TRUE);
}

/* Restores a backup. The current state is saved first as a "prerestore" backup. */
BOOL Backup_Restore(const BackupInfo *b, wchar_t *err, size_t cchErr)
{
    if (err && cchErr) err[0] = 0;

    if (b->isRdp) {
        RdpFile current = { 0 };
        BYTE *data = NULL;
        DWORD size = 0;
        wchar_t *text;
        BOOL ok;
        if (!file_read_all(b->path, &data, &size)) {
            if (err && cchErr) StringCchCopyW(err, cchErr, L"The backup file couldn't be read.");
            return FALSE;
        }
        text = text_decode(data, size, NULL);
        if (!text) {
            free(data);
            if (err && cchErr) StringCchCopyW(err, cchErr, L"The backup contains damaged text.");
            return FALSE;
        }
        free(text);
        current.exists = !file_missing(g_env.rdpPath);
        if (current.exists &&
            (!file_read_all(g_env.rdpPath, &current.original, &current.originalSize) ||
             !save_backup(L"prerestore", TRUE, current.original, current.originalSize, b->path))) {
            if (err && cchErr)
                StringCchCopyW(err, cchErr, L"Couldn't back up Default.rdp. Nothing was changed.");
            ok = FALSE;
        } else {
            ok = Rdp_IsCurrent(&current) && (current.exists ? file_write_atomic(g_env.rdpPath, data, size)
                                                            : file_write_new(g_env.rdpPath, data, size));
            if (!ok && err && cchErr)
                StringCchCopyW(err, cchErr, L"Default.rdp changed or couldn't be written.");
        }
        Rdp_Free(&current);
        free(data);
        return ok;
    }

    return RegFile_Import(b->path, TRUE, NULL, NULL, err, cchErr);
}
