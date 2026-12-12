/*
 * RDC Manager - tests for the core code.
 *
 * Everything runs against a throwaway registry key and temp folder, never the
 * real Remote Desktop data.
 */
#include "../src/ui.h"
#include <stdio.h>

static int g_checks, g_failed;
static wchar_t g_regBase[200], g_dirBase[PATH_CCH];

#define CHECK(cond) do { \
        g_checks++; \
        if (!(cond)) { g_failed++; wprintf(L"  FAIL %hs:%d  %hs\n", __FILE__, __LINE__, #cond); } \
    } while (0)

/* ---------------------------------------------------------------- setup */

static void set_sz(const wchar_t *sub, const wchar_t *name, const wchar_t *val)
{
    HKEY k;
    if (Reg_OpenSub(sub, KEY_SET_VALUE, TRUE, &k) != ERROR_SUCCESS) return;
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)val, (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}

static void set_raw(const wchar_t *sub, const wchar_t *name, DWORD type, const void *data, DWORD cb)
{
    HKEY k;
    if (Reg_OpenSub(sub, KEY_SET_VALUE, TRUE, &k) != ERROR_SUCCESS) return;
    RegSetValueExW(k, name, 0, type, (const BYTE *)data, cb);
    RegCloseKey(k);
}

static void set_dword(const wchar_t *sub, const wchar_t *name, DWORD v)
{
    set_raw(sub, name, REG_DWORD, &v, sizeof(v));
}

static void set_cred(const wchar_t *host, const wchar_t *user)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, g_env.credKey, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)
            != ERROR_SUCCESS) return;
    RegSetValueExW(k, host, 0, REG_SZ, (const BYTE *)user, (DWORD)((wcslen(user) + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
}

static BOOL key_exists(const wchar_t *sub)
{
    HKEY k;
    if (Reg_OpenSub(sub, KEY_READ, FALSE, &k) != ERROR_SUCCESS) return FALSE;
    RegCloseKey(k);
    return TRUE;
}

static BOOL value_exists(const wchar_t *sub, const wchar_t *name)
{
    HKEY k;
    BOOL ok;
    if (Reg_OpenSub(sub, KEY_READ, FALSE, &k) != ERROR_SUCCESS) return FALSE;
    ok = RegQueryValueExW(k, name, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
    RegCloseKey(k);
    return ok;
}

static void delete_dir(const wchar_t *dir)
{
    wchar_t from[PATH_CCH + 2];
    SHFILEOPSTRUCTW op;
    ZeroMemory(from, sizeof(from));
    StringCchCopyW(from, PATH_CCH, dir);
    ZeroMemory(&op, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    SHFileOperationW(&op);
}

/* Starts every test from an empty sandbox. */
static void reset(void)
{
    RegDeleteTreeW(HKEY_CURRENT_USER, g_regBase);
    RegDeleteKeyW(HKEY_CURRENT_USER, g_regBase);
    delete_dir(g_dirBase);
    Env_InitSandbox(g_regBase, g_dirBase);
    dir_ensure(g_dirBase);
}

static void seed(void)
{
    static const BYTE cert[20] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20 };

    set_sz(L"Default", L"MRU0", L"alpha");
    set_sz(L"Default", L"MRU1", L"beta");
    set_sz(L"Default", L"MRU3", L"10.0.0.7");       /* MRU2 left as a gap on purpose */
    set_sz(L"Default", L"MRU4", L"ALPHA");          /* duplicate of MRU0 */
    set_dword(L"Default", L"SomethingElse", 7);

    set_sz(L"Servers\\alpha", L"UsernameHint", L"CONTOSO\\alex");
    set_raw(L"Servers\\alpha", L"CertHash", REG_BINARY, cert, sizeof(cert));
    set_raw(L"Servers\\beta", L"CertHash", REG_BINARY, cert, sizeof(cert));
    set_sz(L"Servers\\orphan", L"UsernameHint", L"sam");

    set_dword(L"LocalDevices", L"beta", 0x4C);
    set_dword(L"LocalDevices", L"gamma", 0x44);

    set_cred(L"alpha", L"CONTOSO\\alex");
    set_cred(L"delta", L"root");
}

/* ---------------------------------------------------------------- tests */

static void test_load(void)
{
    HostList l = { 0 };
    Host *h;

    wprintf(L"model: load\n");
    reset();
    seed();
    Model_Load(&l);

    CHECK(l.n == 6);                                /* alpha beta 10.0.0.7 orphan gamma delta */
    CHECK(l.n >= 3 && str_ieq(l.v[0].name, L"alpha") && l.v[0].mru == 0);
    CHECK(l.n >= 3 && str_ieq(l.v[1].name, L"beta") && l.v[1].mru == 1);
    CHECK(l.n >= 3 && str_ieq(l.v[2].name, L"10.0.0.7") && l.v[2].mru == 2);

    h = Model_Find(&l, L"ALPHA");
    CHECK(h && h->hasUser && wcscmp(h->user, L"CONTOSO\\alex") == 0);
    CHECK(h && h->hasCert && h->hasCred && !h->hasDevices);
    CHECK(h && wcscmp(h->credUser, L"CONTOSO\\alex") == 0);

    h = Model_Find(&l, L"beta");
    CHECK(h && !h->hasUser && h->hasCert && h->hasDevices && h->devices == 0x4C && !h->hasCred);

    h = Model_Find(&l, L"orphan");
    CHECK(h && h->mru == -1 && h->hasUser && !h->hasCert);
    h = Model_Find(&l, L"gamma");
    CHECK(h && h->mru == -1 && h->hasDevices && h->devices == 0x44);
    h = Model_Find(&l, L"delta");
    CHECK(h && h->mru == -1 && h->hasCred && wcscmp(h->credUser, L"root") == 0);
    CHECK(Model_Find(&l, L"nobody") == NULL);

    Model_Free(&l);

    /* a machine that has never used Remote Desktop */
    reset();
    Model_Load(&l);
    CHECK(l.n == 0);
    Model_Free(&l);
}

static void test_mru(void)
{
    wchar_t m[MRU_MAX][NAME_MAX_CCH];
    wchar_t name[32];
    int n, i;

    wprintf(L"model: dropdown list\n");
    reset();
    seed();

    n = Mru_Read(m);
    CHECK(n == 3);

    CHECK(Host_RemoveFromMru(L"BETA"));
    n = Mru_Read(m);
    CHECK(n == 2 && str_ieq(m[0], L"alpha") && str_ieq(m[1], L"10.0.0.7"));
    CHECK(value_exists(L"Default", L"MRU0") && value_exists(L"Default", L"MRU1"));
    CHECK(!value_exists(L"Default", L"MRU2") && !value_exists(L"Default", L"MRU3"));
    CHECK(!value_exists(L"Default", L"MRU4"));
    CHECK(value_exists(L"Default", L"SomethingElse"));      /* unrelated values are left alone */

    CHECK(Host_RemoveFromMru(L"not-there"));
    CHECK(Mru_Read(m) == 2);

    CHECK(Host_AddToMru(L"newbox"));
    n = Mru_Read(m);
    CHECK(n == 3 && str_ieq(m[0], L"newbox") && str_ieq(m[1], L"alpha"));

    CHECK(Host_AddToMru(L"10.0.0.7"));                       /* already there: moves to the top */
    n = Mru_Read(m);
    CHECK(n == 3 && str_ieq(m[0], L"10.0.0.7") && str_ieq(m[1], L"newbox") && str_ieq(m[2], L"alpha"));

    CHECK(Host_MoveMru(L"alpha", -1));
    n = Mru_Read(m);
    CHECK(n == 3 && str_ieq(m[1], L"alpha") && str_ieq(m[2], L"newbox"));
    CHECK(Host_MoveMru(L"alpha", 1));
    CHECK(!Host_MoveMru(L"10.0.0.7", -1));                   /* already at the top */
    CHECK(!Host_MoveMru(L"alpha", 1));                       /* already at the bottom */
    CHECK(!Host_MoveMru(L"not-there", 1));
    CHECK(!Host_AddToMru(L""));

    /* the dropdown holds ten entries; the oldest falls off */
    for (i = 0; i < 12; i++) {
        StringCchPrintfW(name, ARRAY_LEN(name), L"pc%02d", i);
        CHECK(Host_AddToMru(name));
    }
    n = Mru_Read(m);
    CHECK(n == MRU_MAX && str_ieq(m[0], L"pc11") && str_ieq(m[9], L"pc02"));

    /* moving one entry to a place keeps every other entry in order */
    CHECK(Host_MoveMruTo(L"pc11", 3));                       /* down from the top */
    n = Mru_Read(m);
    CHECK(n == MRU_MAX && str_ieq(m[0], L"pc10") && str_ieq(m[1], L"pc09") && str_ieq(m[2], L"pc08"));
    CHECK(str_ieq(m[3], L"pc11") && str_ieq(m[4], L"pc07") && str_ieq(m[9], L"pc02"));
    CHECK(Host_MoveMruTo(L"PC03", 1));                       /* up, and names match without case */
    n = Mru_Read(m);
    CHECK(n == MRU_MAX && str_ieq(m[0], L"pc10") && str_ieq(m[1], L"pc03") && str_ieq(m[2], L"pc09"));
    CHECK(str_ieq(m[4], L"pc11") && str_ieq(m[8], L"pc04") && str_ieq(m[9], L"pc02"));
    CHECK(Host_MoveMruTo(L"pc10", 99));                      /* past the end means the bottom */
    n = Mru_Read(m);
    CHECK(n == MRU_MAX && str_ieq(m[0], L"pc03") && str_ieq(m[8], L"pc02") && str_ieq(m[9], L"pc10"));
    CHECK(Host_MoveMruTo(L"pc10", -5));                      /* before the start means the top */
    n = Mru_Read(m);
    CHECK(n == MRU_MAX && str_ieq(m[0], L"pc10") && str_ieq(m[1], L"pc03") && str_ieq(m[9], L"pc02"));
    CHECK(Host_MoveMruTo(L"pc03", 1));                       /* already there: nothing changes */
    n = Mru_Read(m);
    CHECK(n == MRU_MAX && str_ieq(m[0], L"pc10") && str_ieq(m[1], L"pc03") && str_ieq(m[2], L"pc09"));
    CHECK(!Host_MoveMruTo(L"not-there", 0));
    CHECK(Mru_Read(m) == MRU_MAX);
    CHECK(value_exists(L"Default", L"SomethingElse"));

    CHECK(Mru_Write(NULL, 0));
    CHECK(Mru_Read(m) == 0);
    CHECK(value_exists(L"Default", L"SomethingElse"));

    /* A dropdown edit must not silently discard an entry we could not read. */
    set_sz(L"Default", L"MRU0", L"keep");
    set_dword(L"Default", L"MRU1", 42);
    CHECK(!Host_AddToMru(L"new"));
    CHECK(Mru_Read(m) == 1 && str_ieq(m[0], L"keep"));
    CHECK(value_exists(L"Default", L"MRU1"));
}

static void test_host_ops(void)
{
    HostList l = { 0 };
    Host *h;

    wprintf(L"model: per-computer data\n");
    reset();
    seed();

    /* clearing the username keeps the key while the certificate is still there */
    CHECK(Host_ClearUser(L"alpha"));
    CHECK(key_exists(L"Servers\\alpha") && !value_exists(L"Servers\\alpha", L"UsernameHint"));
    CHECK(Host_ClearCert(L"alpha"));
    CHECK(!key_exists(L"Servers\\alpha"));                   /* empty key is removed */
    CHECK(Host_ClearCert(L"alpha"));                         /* doing it again is fine */

    CHECK(Host_SetUser(L"brandnew", L"me"));
    CHECK(value_exists(L"Servers\\brandnew", L"UsernameHint"));
    CHECK(Host_SetUser(L"brandnew", L""));                   /* empty username = forget */
    CHECK(!key_exists(L"Servers\\brandnew"));
    CHECK(!Host_SetUser(L"bad\\name", L"me"));               /* can't escape the Servers key */
    CHECK(!key_exists(L"Servers\\bad"));

    CHECK(Host_ClearDevices(L"beta"));
    CHECK(!value_exists(L"LocalDevices", L"beta") && value_exists(L"LocalDevices", L"gamma"));

    CHECK(Host_DeleteCred(L"alpha"));
    CHECK(!Host_DeleteCred(L"alpha"));

    CHECK(Host_RemoveAll(L"beta"));
    CHECK(Host_RemoveAll(L"delta"));
    Model_Load(&l);
    CHECK(Model_Find(&l, L"beta") == NULL);
    CHECK(Model_Find(&l, L"delta") == NULL);
    h = Model_Find(&l, L"alpha");
    CHECK(h && h->mru == 0 && !h->hasUser && !h->hasCert && !h->hasCred);
    CHECK(Model_Find(&l, L"orphan") != NULL);
    Model_Free(&l);

    reset();
    seed();
    set_dword(L"Default", L"MRU1", 42);
    CHECK(!Host_RemoveAll(L"alpha"));
    Model_Load(&l);
    h = Model_Find(&l, L"alpha");
    CHECK(h && h->hasUser && h->hasCert && h->hasCred);
    Model_Free(&l);
}

static wchar_t *read_text(const wchar_t *path)
{
    BYTE *data = NULL;
    DWORD size = 0;
    wchar_t *t;
    if (!file_read_all(path, &data, &size)) return xwcsdup(L"");
    t = text_decode(data, size, NULL);
    free(data);
    return t ? t : xwcsdup(L"");
}

static void write_text(const wchar_t *path, const wchar_t *text)
{
    text_write_utf16(path, text, wcslen(text));
}

static void test_regfile(void)
{
    static const wchar_t multi[] = L"one\0two\0";
    BYTE big[70];
    wchar_t a[PATH_CCH], b[PATH_CCH], bad[PATH_CCH], err[256];
    wchar_t *ta, *tb;
    int keys = 0, values = 0, i;
    HKEY k;

    wprintf(L"regfile: export, import, round trip\n");
    reset();
    seed();
    for (i = 0; i < (int)sizeof(big); i++) big[i] = (BYTE)(i * 3);
    set_raw(L"Servers\\alpha", L"Big", REG_BINARY, big, sizeof(big));
    set_raw(L"Servers\\alpha", L"Empty", REG_BINARY, big, 0);
    set_raw(L"Default\\AddIns\\Thing", L"List", REG_MULTI_SZ, multi, sizeof(multi));
    set_sz(L"Default\\AddIns\\Thing", L"Tricky \"name\" with \\ slash", L"C:\\path\\with \"quotes\"");
    set_sz(L"Default\\AddIns\\Thing", L"", L"default value");
    set_sz(L"Default\\AddIns\\Thing", L"Blank", L"");
    set_sz(L"Default\\AddIns\\Thing", L"Lines", L"first\r\nsecond");
    set_raw(L"Default\\AddIns\\Thing", L"Expand", REG_EXPAND_SZ, L"%TEMP%", 14);

    path_join(a, ARRAY_LEN(a), g_dirBase, L"a.reg");
    path_join(b, ARRAY_LEN(b), g_dirBase, L"b.reg");
    path_join(bad, ARRAY_LEN(bad), g_dirBase, L"bad.reg");

    CHECK(RegFile_Export(a));
    ta = read_text(a);
    CHECK(str_istarts(ta, L"Windows Registry Editor Version 5.00"));
    CHECK(wcsstr(ta, L"[HKEY_CURRENT_USER\\Software\\Microsoft\\Terminal Server Client\\Servers\\alpha]") != NULL);
    CHECK(wcsstr(ta, L"\"UsernameHint\"=\"CONTOSO\\\\alex\"") != NULL);
    CHECK(wcsstr(ta, L"\"beta\"=dword:0000004c") != NULL);
    CHECK(wcsstr(ta, L"\"CertHash\"=hex:01,02,03") != NULL);
    CHECK(wcsstr(ta, g_regBase) == NULL);                    /* sandbox path never leaks into the file */

    /* wreck the registry, then restore from the file */
    Host_RemoveAll(L"alpha");
    Host_RemoveAll(L"beta");
    Host_AddToMru(L"added-later");
    Host_SetUser(L"added-later", L"someone");
    set_dword(L"LocalDevices", L"added-later", 1);

    CHECK(RegFile_Import(a, TRUE, &keys, &values, err, ARRAY_LEN(err)));
    CHECK(keys >= 6 && values >= 15);
    CHECK(!key_exists(L"Servers\\added-later"));
    CHECK(!value_exists(L"LocalDevices", L"added-later"));

    CHECK(RegFile_Export(b));
    tb = read_text(b);
    CHECK(wcscmp(ta, tb) == 0);                              /* identical after the round trip */
    free(tb);

    /* a merge (no replace) keeps what the file doesn't mention */
    Host_SetUser(L"added-later", L"someone");
    CHECK(RegFile_Import(a, FALSE, NULL, NULL, err, ARRAY_LEN(err)));
    CHECK(key_exists(L"Servers\\added-later"));
    free(ta);

    wprintf(L"regfile: rejects bad or foreign files\n");
    write_text(bad, L"REGEDIT4\r\n\r\n[HKEY_CURRENT_USER\\Software\\Microsoft\\Terminal Server Client]\r\n");
    CHECK(!RegFile_Import(bad, TRUE, NULL, NULL, err, ARRAY_LEN(err)));
    CHECK(err[0] != 0);
    CHECK(key_exists(L"Servers\\added-later"));              /* nothing was wiped */

    write_text(bad, L"");
    CHECK(!RegFile_Import(bad, TRUE, NULL, NULL, err, ARRAY_LEN(err)));

    /* broken halfway through: must be rejected before anything is changed */
    write_text(bad,
        L"Windows Registry Editor Version 5.00\r\n\r\n"
        L"[HKEY_CURRENT_USER\\Software\\Microsoft\\Terminal Server Client\\Servers\\x]\r\n"
        L"\"UsernameHint\"=\"ok\"\r\n"
        L"\"Broken\"=hex:zz\r\n");
    CHECK(!RegFile_Import(bad, TRUE, NULL, NULL, err, ARRAY_LEN(err)));
    CHECK(wcsstr(err, L"Line 5") != NULL);
    CHECK(key_exists(L"Servers\\added-later") && !key_exists(L"Servers\\x"));

    /* keys outside Terminal Server Client are ignored, including look-alike names */
    write_text(bad,
        L"Windows Registry Editor Version 5.00\r\n\r\n"
        L"[HKEY_CURRENT_USER\\Software\\RdcmTestEvil]\r\n\"a\"=\"b\"\r\n\r\n"
        L"[HKEY_CURRENT_USER\\Software\\Microsoft\\Terminal Server ClientEvil]\r\n\"a\"=\"b\"\r\n\r\n"
        L"[HKEY_LOCAL_MACHINE\\Software\\Microsoft\\Terminal Server Client]\r\n\"a\"=\"b\"\r\n\r\n"
        L"[HKEY_CURRENT_USER\\Software\\Microsoft\\Terminal Server Client\\Servers\\good]\r\n"
        L"\"UsernameHint\"=\"fine\"\r\n");
    keys = 0;
    CHECK(RegFile_Import(bad, FALSE, &keys, NULL, err, ARRAY_LEN(err)));
    CHECK(keys == 1 && key_exists(L"Servers\\good"));
    CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RdcmTestEvil", 0, KEY_READ, &k) != ERROR_SUCCESS);
    CHECK(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Terminal Server ClientEvil", 0, KEY_READ, &k)
          != ERROR_SUCCESS);

    /* a file with only foreign keys has nothing for us */
    write_text(bad,
        L"Windows Registry Editor Version 5.00\r\n\r\n[HKEY_CURRENT_USER\\Software\\RdcmTestEvil]\r\n\"a\"=\"b\"\r\n");
    CHECK(!RegFile_Import(bad, TRUE, NULL, NULL, err, ARRAY_LEN(err)));
    CHECK(key_exists(L"Servers\\good"));

    CHECK(!RegFile_Import(L"Z:\\does\\not\\exist.reg", TRUE, NULL, NULL, err, ARRAY_LEN(err)));
}

static void test_damaged_registry_files(void)
{
    static const wchar_t prefix[] =
        L"Windows Registry Editor Version 5.00\r\n\r\n"
        L"[HKEY_CURRENT_USER\\" TSC_CANON L"\\Servers\\new]\r\n";
    static const wchar_t *const bad[] = {
        L"\"Name\"=\"ok\"garbage", L"\"Data\"=hex:ab,\\\r\n", L"\"Data\"=hex:ab,",
        L"[HKEY_CURRENT_USER\\" TSC_CANON L"]garbage",
        L"[HKEY_CURRENT_USER\\" TSC_CANON L"\\Servers\\\\bad]"
    };
    wchar_t file[PATH_CCH], err[256];
    WStr s = { 0 };
    size_t i;

    wprintf(L"regfile: damaged data must not replace history\n");
    reset();
    path_join(file, ARRAY_LEN(file), g_dirBase, L"damaged.reg");
    for (i = 0; i < ARRAY_LEN(bad) + 2; i++) {
        set_sz(L"Servers\\keep", L"UsernameHint", L"me");
        ws_clear(&s);
        ws_append(&s, prefix);
        if (i < ARRAY_LEN(bad)) {
            ws_append(&s, bad[i]);
        } else if (i == ARRAY_LEN(bad)) {
            ws_putc(&s, 0);
            ws_append(&s, L"broken line");
        } else {
            ws_append(&s, L"[HKEY_CURRENT_USER\\" TSC_CANON L"\\Servers\\");
            while (s.len < 1100) ws_putc(&s, L'x');
            ws_putc(&s, L']');
        }
        CHECK(text_write_utf16(file, s.p, s.len));
        CHECK(!RegFile_Import(file, TRUE, NULL, NULL, err, ARRAY_LEN(err)));
        CHECK(err[0] && key_exists(L"Servers\\keep") && !key_exists(L"Servers\\new"));
        reset();
    }
    ws_free(&s);

    /* A registry name with a line break can't be represented safely in .reg. */
    set_sz(L"Default", L"bad\nname", L"text");
    CHECK(!RegFile_Export(file));
    CHECK(!file_exists(file));
}

static void test_registry_depth(void)
{
    wchar_t file[PATH_CCH], err[256], value[32];
    int pass, i;
    wprintf(L"regfile: restore 32 levels, reject partial exports at 33\n");
    reset();
    path_join(file, ARRAY_LEN(file), g_dirBase, L"deep.reg");
    for (pass = 0; pass < 2; pass++) {
        HKEY parent = NULL;
        LSTATUS status = Reg_OpenSub(L"Servers", KEY_READ | KEY_WRITE, !pass, &parent);
        CHECK(status == ERROR_SUCCESS);
        if (status != ERROR_SUCCESS) return;
        /* Windows limits the number of components in a single RegOpenKeyEx call. */
        for (i = 1; i < 32; i++) {
            HKEY child;
            if (pass)
                status = RegOpenKeyExW(parent, L"sub", 0, KEY_READ | KEY_WRITE, &child);
            else
                status = RegCreateKeyExW(parent, L"sub", 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &child, NULL);
            RegCloseKey(parent);
            CHECK(status == ERROR_SUCCESS);
            if (status != ERROR_SUCCESS) return;
            parent = child;
        }
        if (!pass) {
            CHECK(RegSetValueExW(parent, L"Name", 0, REG_SZ, (const BYTE *)L"text", sizeof(L"text")) == ERROR_SUCCESS);
            RegCloseKey(parent);
            CHECK(RegFile_Export(file));
            CHECK(Reg_DeleteBranch(NULL, L"Servers") && !key_exists(L"Servers"));
            CHECK(RegFile_Import(file, TRUE, NULL, NULL, err, ARRAY_LEN(err)));
        } else {
            HKEY extra;
            CHECK(Reg_GetSz(parent, L"Name", value, ARRAY_LEN(value)) && wcscmp(value, L"text") == 0);
            status = RegCreateKeyExW(parent, L"extra", 0, NULL, 0, KEY_READ, NULL, &extra, NULL);
            CHECK(status == ERROR_SUCCESS);
            if (status == ERROR_SUCCESS) RegCloseKey(extra);
            RegCloseKey(parent);
            CHECK(DeleteFileW(file));
            CHECK(!RegFile_Export(file) && !file_exists(file));
            CHECK(!Backup_BeforeRegChange());
        }
    }
}

static void test_backups(void)
{
    BackupInfo *v = NULL;
    wchar_t err[256];
    HostList l = { 0 };
    int n, i, regs = 0, rdps = 0;

    wprintf(L"backups: create, list, restore\n");
    reset();
    seed();
    write_text(g_env.rdpPath, L"screen mode id:i:2\r\n");

    /* every change gets its own backup, even two in the same second */
    CHECK(Backup_BeforeRegChange());
    Host_RemoveFromMru(L"beta");
    CHECK(Backup_BeforeRegChange());
    CHECK(Backup_BeforeRdpChange());
    n = Backup_List(&v);
    CHECK(n == 3);
    for (i = 0; i < n; i++) {
        if (v[i].isRdp) rdps++; else regs++;
        CHECK(str_ieq(v[i].kind, L"auto"));
        CHECK(v[i].size > 0);
    }
    CHECK(regs == 2 && rdps == 1);
    CHECK(n == 3 && v[0].isRdp && !v[2].isRdp);              /* newest first */

    /* change things, then restore the oldest registry backup and the Default.rdp one */
    Host_RemoveAll(L"alpha");
    write_text(g_env.rdpPath, L"screen mode id:i:1\r\n");
    CHECK(Backup_Restore(&v[2], err, ARRAY_LEN(err)));
    CHECK(Backup_Restore(&v[0], err, ARRAY_LEN(err)));
    free(v);

    Model_Load(&l);
    CHECK(Model_Find(&l, L"alpha") != NULL && Model_Find(&l, L"alpha")->hasCert);
    CHECK(Model_Find(&l, L"beta") != NULL && Model_Find(&l, L"beta")->mru == 1);
    Model_Free(&l);
    {
        wchar_t *t = read_text(g_env.rdpPath);
        CHECK(wcscmp(t, L"screen mode id:i:2\r\n") == 0);
        free(t);
    }

    n = Backup_List(&v);                                     /* 3 originals + 2 "prerestore" */
    CHECK(n == 5);
    regs = 0;
    for (i = 0; i < n; i++)
        if (str_ieq(v[i].kind, L"prerestore")) regs++;
    CHECK(regs == 2);
    free(v);

    CHECK(Backup_Create(L"manual", TRUE, TRUE));
    n = Backup_List(&v);
    CHECK(n == 7);
    free(v);

    /* only the newest 100 automatic backups are kept; manual ones are never pruned */
    wprintf(L"backups: old automatic backups are pruned\n");
    for (i = 0; i < 105; i++)
        CHECK(Backup_BeforeRegChange());
    n = Backup_List(&v);
    regs = rdps = 0;
    for (i = 0; i < n; i++) {
        if (str_ieq(v[i].kind, L"auto") && !v[i].isRdp) regs++;
        if (str_ieq(v[i].kind, L"manual")) rdps++;
    }
    CHECK(regs == 100 && rdps == 2);
    free(v);
}

static void test_restore_safety(void)
{
    BackupInfo *v = NULL;
    wchar_t err[256], *text;
    int n;

    wprintf(L"backups: undo the first change on a new PC\n");
    reset();
    CHECK(Backup_BeforeRegChange());
    CHECK(Host_AddToMru(L"first"));
    CHECK(Host_SetUser(L"first", L"user"));
    n = Backup_List(&v);
    CHECK(n == 1 && Backup_Restore(&v[0], err, ARRAY_LEN(err)));
    CHECK(!value_exists(L"Default", L"MRU0") && !key_exists(L"Servers\\first"));
    free(v);

    wprintf(L"backups: failed safety copy leaves the current file alone\n");
    reset();
    write_text(g_env.rdpPath, L"audiomode:i:2\r\n");
    CHECK(Backup_BeforeRdpChange());
    n = Backup_List(&v);
    write_text(g_env.rdpPath, L"audiomode:i:1\r\n");
    /* A file in place of the backup folder makes a new backup impossible. */
    StringCchCopyW(g_env.backupDir, ARRAY_LEN(g_env.backupDir), g_env.rdpPath);
    CHECK(n == 1 && !Backup_Restore(&v[0], err, ARRAY_LEN(err)) && err[0]);
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"audiomode:i:1\r\n") == 0);
    free(text);
    free(v);

    reset();
    seed();
    CHECK(Backup_BeforeRegChange());
    n = Backup_List(&v);
    CHECK(Host_SetUser(L"added", L"user"));
    g_env.backupDir[0] = 0;
    CHECK(n == 1 && !Backup_Restore(&v[0], err, ARRAY_LEN(err)) && err[0]);
    CHECK(key_exists(L"Servers\\added"));
    free(v);
    CHECK(Backup_List(&v) == 0 && !v);

    reset();
    write_text(g_env.rdpPath, L"audiomode:i:2\r\n");
    CHECK(Backup_BeforeRdpChange());
    n = Backup_List(&v);
    CHECK(DeleteFileW(g_env.rdpPath));
    CHECK(n == 1 && Backup_Restore(&v[0], err, ARRAY_LEN(err)));
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"audiomode:i:2\r\n") == 0);
    free(text);
    CHECK(n == 1 && file_write_atomic(v[0].path, "\xff\xfeX", 3));
    CHECK(n == 1 && !Backup_Restore(&v[0], err, ARRAY_LEN(err)));
    free(v);
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"audiomode:i:2\r\n") == 0);
    free(text);
}

static void test_retention(void)
{
    BackupInfo *v = NULL;
    wchar_t err[256], file[PATH_CCH], source[PATH_CCH] = L"";
    int n, i, automatic = 0, before = 0, manual = 0;

    wprintf(L"backups: keep manual files and the selected recovery copy\n");
    reset();
    write_text(g_env.rdpPath, L"audiomode:i:2\r\n");
    CHECK(Backup_Create(L"manual", FALSE, TRUE));
    path_join(file, ARRAY_LEN(file), g_env.backupDir, L"20250101-000000-auto-personal.rdp");
    write_text(file, L"test:s:personal\r\n");
    for (i = 0; i < 101; i++) {
        CHECK(Backup_BeforeRdpChange());
        CHECK(Backup_Create(L"prerestore", FALSE, TRUE));
    }
    n = Backup_List(&v);
    CHECK(n == 202);
    for (i = n - 1; i >= 0; i--) {
        if (str_ieq(v[i].kind, L"prerestore")) {
            StringCchCopyW(source, ARRAY_LEN(source), v[i].path);
            CHECK(Backup_Restore(&v[i], err, ARRAY_LEN(err)));
            break;
        }
    }
    free(v);
    CHECK(file_exists(source) && file_exists(file));
    n = Backup_List(&v);
    for (i = 0; i < n; i++) {
        if (str_ieq(v[i].kind, L"auto")) automatic++;
        if (str_ieq(v[i].kind, L"prerestore")) before++;
        if (str_ieq(v[i].kind, L"manual")) manual++;
    }
    CHECK(automatic == 100 && before == 100 && manual == 2);
    free(v);
}

static void test_rdpfile(void)
{
    RdpFile f = { 0 };
    wchar_t *t;
    int at;

    wprintf(L"rdpfile: load, edit, save\n");
    reset();
    CHECK(!Rdp_Load(&f) && !f.exists && f.n == 0);

    write_text(g_env.rdpPath,
        L"screen mode id:i:2\r\n"
        L"full address:s:server01:3390\r\n"
        L"this line is nonsense\r\n"
        L"\r\n"
        L"winposstr:s:0,1,100,100,900,700\r\n"
        L"audiomode:i:0");
    SetFileAttributesW(g_env.rdpPath, FILE_ATTRIBUTE_HIDDEN);

    CHECK(Rdp_Load(&f) && f.exists);
    CHECK(f.n == 5);
    at = Rdp_Find(&f, L"FULL ADDRESS");
    CHECK(at == 1 && f.v[at].type == L's' && wcscmp(f.v[at].value, L"server01:3390") == 0);
    CHECK(f.v[2].name == NULL && wcscmp(f.v[2].value, L"this line is nonsense") == 0);
    at = Rdp_Find(&f, L"audiomode");
    CHECK(at == 4 && wcscmp(f.v[at].value, L"0") == 0);
    CHECK(Rdp_Find(&f, L"missing") == -1);

    Rdp_Set(&f, L"audiomode", L'i', L"2");
    Rdp_Set(&f, L"redirectclipboard", L'i', L"1");
    Rdp_Delete(&f, Rdp_Find(&f, L"winposstr"));
    CHECK(f.n == 5);
    CHECK(Rdp_Save(&f));
    CHECK(GetFileAttributesW(g_env.rdpPath) & FILE_ATTRIBUTE_HIDDEN);   /* stays hidden */

    t = read_text(g_env.rdpPath);
    CHECK(wcscmp(t,
        L"screen mode id:i:2\r\n"
        L"full address:s:server01:3390\r\n"
        L"this line is nonsense\r\n"
        L"audiomode:i:2\r\n"
        L"redirectclipboard:i:1\r\n") == 0);
    free(t);
    Rdp_Free(&f);

    /* older files are plain ANSI text, not UTF-16 */
    {
        static const char ansi[] = "screen mode id:i:1\r\nusername:s:bob\r\n";
        SetFileAttributesW(g_env.rdpPath, FILE_ATTRIBUTE_NORMAL);
        CHECK(file_write_atomic(g_env.rdpPath, ansi, sizeof(ansi) - 1));
        CHECK(Rdp_Load(&f) && f.n == 2);
        at = Rdp_Find(&f, L"username");
        CHECK(at == 1 && wcscmp(f.v[at].value, L"bob") == 0);
        Rdp_Free(&f);
    }

    CHECK(Rdp_KnownType(L"Screen Mode ID") == L'i');
    CHECK(Rdp_KnownType(L"full address") == L's');
    CHECK(Rdp_KnownType(L"made up") == 0);
    CHECK(Rdp_Describe(L"audiomode")[0] != 0);
    CHECK(Rdp_Describe(L"made up")[0] == 0);
}

static void test_rdp_safety(void)
{
    static const wchar_t broken[] = L"audiomode:i:0\r\n\0username:s:alex\r\n";
    RdpFile f = { 0 };
    wchar_t *text;
    HANDLE held;

    wprintf(L"rdpfile: preserve other edits, malformed files and spaces\n");
    reset();
    write_text(g_env.rdpPath, L"custom:s:leave this  \r\naudiomode:i:1\r\n");
    CHECK(Rdp_Load(&f));
    CHECK(f.n == 2 && wcscmp(f.v[0].value, L"leave this  ") == 0);
    Rdp_Set(&f, L"audiomode", L'i', L"0");
    write_text(g_env.rdpPath, L"custom:s:changed now \r\naudiomode:i:1\r\n");
    CHECK(!Rdp_Save(&f));
    text = read_text(g_env.rdpPath);
    CHECK(wcsstr(text, L"changed now") != NULL);
    free(text);

    CHECK(text_write_utf16(g_env.rdpPath, broken, ARRAY_LEN(broken) - 1));
    CHECK(!Rdp_Load(&f));
    Rdp_Set(&f, L"audiomode", L'i', L"0");
    CHECK(!Rdp_Save(&f));
    CHECK(file_write_atomic(g_env.rdpPath, "\xFF\xFEZ", 3));
    CHECK(!Rdp_Load(&f));
    CHECK(f.exists && f.readError);

    write_text(g_env.rdpPath, L"custom:s:a\r\nCUSTOM:s:b\r\n");
    CHECK(Rdp_Load(&f) && !f.readError && Rdp_IsCurrent(&f));
    Rdp_Edit(&f, 1, L"c");
    CHECK(Rdp_Save(&f) && Rdp_IsCurrent(&f));
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"custom:s:a\r\nCUSTOM:s:c\r\n") == 0);
    free(text);
    CHECK(DeleteFileW(g_env.rdpPath));
    CHECK(!Rdp_Save(&f) && !file_exists(g_env.rdpPath));
    CHECK(!Rdp_Load(&f) && !f.exists && !f.readError);
    Rdp_Set(&f, L"new", L's', L"value");
    write_text(g_env.rdpPath, L"from Notepad");
    CHECK(!Rdp_Save(&f));
    held = CreateFileW(g_env.rdpPath, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(!Rdp_Load(&f) && f.readError && !Backup_BeforeRdpChange());
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    CHECK(!Rdp_Save(&f));
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"from Notepad") == 0);
    free(text);
    CHECK(DeleteFileW(g_env.rdpPath));
    CHECK(!Rdp_Load(&f) && !f.readError);
    Rdp_Set(&f, L"new", L's', L"first");
    CHECK(Rdp_Save(&f) && f.exists && Rdp_IsCurrent(&f));
    Rdp_Set(&f, L"new", L's', L"second");
    CHECK(Rdp_Save(&f) && Rdp_IsCurrent(&f));
    Rdp_Free(&f);
}

static void test_cleanup(void)
{
    wchar_t p[PATH_CCH], unrelated[PATH_CCH];
    DirStat st;
    ULONGLONG bytes = 0;
    int deleted = 0, failed = 0;
    HANDLE held;

    wprintf(L"cleanup: screen cache and jump list\n");
    reset();
    Cache_Stat(&st);
    CHECK(st.files == 0 && st.bytes == 0);
    Cache_Clear(&deleted, &failed);
    CHECK(deleted == 0 && failed == 0);
    CHECK(!Jump_Stat(&bytes));
    CHECK(Jump_Clear());

    dir_ensure(g_env.cacheDir);
    path_join(unrelated, ARRAY_LEN(unrelated), g_env.cacheDir, L"Cache-notes.bin");
    CHECK(file_write_atomic(unrelated, "keep", 4));
    path_join(p, ARRAY_LEN(p), g_env.cacheDir, L"Cache0000.bin");
    CHECK(file_write_atomic(p, "0123456789", 10));
    path_join(p, ARRAY_LEN(p), g_env.cacheDir, L"bcache24.bmc");
    CHECK(file_write_atomic(p, "abcde", 5));
    CHECK(SetFileAttributesW(p, FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN));
    Cache_Stat(&st);
    CHECK(st.files == 2 && st.bytes == 15);

    /* a file held open (as a live session would) can't be deleted and is reported */
    held = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    Cache_Clear(&deleted, &failed);
    CHECK(deleted == 1 && failed == 1);
    CloseHandle(held);
    CHECK((GetFileAttributesW(p) & FILE_ATTRIBUTE_READONLY) != 0);
    Cache_Clear(&deleted, &failed);
    CHECK(deleted == 1 && failed == 0);
    Cache_Stat(&st);
    CHECK(st.files == 0);
    CHECK(file_exists(unrelated));
    StringCchCopyW(g_env.cacheDir, ARRAY_LEN(g_env.cacheDir), unrelated);
    CHECK(!Cache_Stat(&st));
    Cache_Clear(&deleted, &failed);
    CHECK(!deleted && failed && file_exists(unrelated));

    CHECK(file_write_atomic(g_env.jumpAuto, "jump", 4));
    CHECK(Jump_Stat(&bytes) && bytes == 4);
    CHECK(Jump_Clear());
    CHECK(!Jump_Stat(&bytes));
}

static void test_atomic_writes(void)
{
    wchar_t reserved[PATH_CCH + 48], *text;
    HANDLE held;
    DWORD attrs = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY;

    wprintf(L"files: collisions, attributes and failed replacements\n");
    reset();
    StringCchPrintfW(reserved, ARRAY_LEN(reserved), L"%s.rdcm-%lu-0.tmp", g_env.rdpPath, GetCurrentProcessId());
    write_text(reserved, L"keep");
    write_text(g_env.rdpPath, L"one");
    CHECK(!file_write_new(g_env.rdpPath, "bad", 3));
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"one") == 0);
    free(text);
    CHECK(SetFileAttributesW(g_env.rdpPath, attrs));
    held = CreateFileW(g_env.rdpPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(!text_write_utf16(g_env.rdpPath, L"two", 3));
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    CHECK(file_exists(g_env.rdpPath) && (GetFileAttributesW(g_env.rdpPath) & attrs) == attrs);
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"one") == 0);
    free(text);
    CHECK(text_write_utf16(g_env.rdpPath, L"two", 3));
    CHECK((GetFileAttributesW(g_env.rdpPath) & attrs) == attrs);
    text = read_text(g_env.rdpPath);
    CHECK(wcscmp(text, L"two") == 0);
    free(text);
    text = read_text(reserved);
    CHECK(wcscmp(text, L"keep") == 0);
    free(text);
    SetFileAttributesW(g_env.rdpPath, FILE_ATTRIBUTE_NORMAL);

    held = CreateFileW(g_env.rdpPath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(held != INVALID_HANDLE_VALUE);
    if (held != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER size;
        RdpFile f = { 0 };
        size.QuadPart = FILE_LIMIT + 1;
        CHECK(SetFilePointerEx(held, size, NULL, FILE_BEGIN) && SetEndOfFile(held));
        CloseHandle(held);
        CHECK(!Rdp_Load(&f) && f.readError && f.exists);
        CHECK(!Backup_BeforeRdpChange() && !Rdp_Save(&f));
        Rdp_Free(&f);
    }
}

static void test_demo(void)
{
    HostList hosts = { 0 };
    wchar_t first[PATH_CCH];
    BOOL ok;

    wprintf(L"demo: separate sample data and cleanup on exit\n");
    reset();
    ok = Demo_Setup();
    CHECK(ok);
    if (!ok) return;
    CHECK(g_env.sandbox && !str_ieq(g_env.regRoot, TSC_CANON));
    CHECK(file_exists(g_env.rdpPath) && key_exists(L"Servers\\fileserver01"));
    Model_Load(&hosts);
    CHECK(hosts.n == 8);
    Model_Free(&hosts);
    StringCchCopyW(first, ARRAY_LEN(first), g_env.rdpPath);
    CHECK(!Demo_Setup() && file_exists(first));
    CHECK(File_Recycle(g_env.rdpPath) && !file_exists(first));
    Demo_Teardown();
    CHECK(!key_exists(NULL) && GetFileAttributesW(g_env.cacheDir) == INVALID_FILE_ATTRIBUTES);
    ok = Demo_Setup();
    CHECK(ok);
    if (ok) {
        CHECK(!str_ieq(first, g_env.rdpPath));
        Demo_Teardown();
        CHECK(!file_exists(g_env.rdpPath) && !key_exists(NULL));
    }
}

static void test_util(void)
{
    wchar_t buf[64];
    WStr s = { 0 };
    BOOL utf16 = FALSE;
    wchar_t *t;
    int i;

    wprintf(L"util: strings and text\n");
    StringCchCopyW(buf, ARRAY_LEN(buf), L"  \t hello world \r\n");
    str_trim(buf);
    CHECK(wcscmp(buf, L"hello world") == 0);
    StringCchCopyW(buf, ARRAY_LEN(buf), L"   ");
    str_trim(buf);
    CHECK(buf[0] == 0);

    CHECK(str_ieq(L"HostName", L"hostname") && !str_ieq(L"host", L"hostname"));
    CHECK(str_istarts(L"TERMSRV/box", L"termsrv/") && !str_istarts(L"TER", L"TERMSRV/"));

    for (i = 0; i < 500; i++) ws_appendf(&s, L"%d,", i);
    CHECK(s.len == 1890 && wcsncmp(s.p, L"0,1,2,", 6) == 0);
    ws_clear(&s);
    CHECK(s.len == 0 && s.p[0] == 0);
    ws_free(&s);

    t = text_decode((const BYTE *)"\xFF\xFEh\0i\0", 6, &utf16);
    CHECK(t && utf16 && wcscmp(t, L"hi") == 0);
    free(t);
    t = text_decode((const BYTE *)"\xEF\xBB\xBFok", 5, &utf16);
    CHECK(t && !utf16 && wcscmp(t, L"ok") == 0);
    free(t);
    t = text_decode((const BYTE *)"", 0, &utf16);
    CHECK(t && t[0] == 0);
    free(t);

    path_join(buf, ARRAY_LEN(buf), L"C:\\a", L"b");
    CHECK(wcscmp(buf, L"C:\\a\\b") == 0);
    path_join(buf, ARRAY_LEN(buf), L"C:\\a\\", L"b");
    CHECK(wcscmp(buf, L"C:\\a\\b") == 0);
    path_join(buf, ARRAY_LEN(buf), L"", L"*");
    CHECK(!buf[0]);
    path_join(buf, 5, L"C:\\a", L"file");
    CHECK(!buf[0]);
}

int wmain(void)
{
    wchar_t tmp[PATH_CCH], leaf[64], guid[40];
    GUID id;
    DWORD len = GetTempPathW(ARRAY_LEN(tmp), tmp);

    if (!len || len >= ARRAY_LEN(tmp) || PathIsRelativeW(tmp) ||
        FAILED(CoCreateGuid(&id)) || !StringFromGUID2(&id, guid, ARRAY_LEN(guid))) return 1;
    StringCchPrintfW(g_regBase, ARRAY_LEN(g_regBase), L"Software\\RDC Manager Tests %s", guid);
    StringCchPrintfW(leaf, ARRAY_LEN(leaf), L"rdcm-tests-%s", guid);
    if (!path_join(g_dirBase, ARRAY_LEN(g_dirBase), tmp, leaf) ||
        !CreateDirectoryW(g_dirBase, NULL)) return 1;

    test_util();
    test_load();
    test_mru();
    test_host_ops();
    test_regfile();
    test_damaged_registry_files();
    test_registry_depth();
    test_backups();
    test_restore_safety();
    test_retention();
    test_rdpfile();
    test_rdp_safety();
    test_cleanup();
    test_atomic_writes();
    test_demo();

    /* leave nothing behind */
    RegDeleteTreeW(HKEY_CURRENT_USER, g_regBase);
    RegDeleteKeyW(HKEY_CURRENT_USER, g_regBase);
    delete_dir(g_dirBase);
    CHECK(GetFileAttributesW(g_dirBase) == INVALID_FILE_ATTRIBUTES);

    wprintf(L"\n%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
