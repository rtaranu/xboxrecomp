/*
 * What a failed open returns, on every host.
 *
 * The console, and the Win32 backend through ERROR_PATH_NOT_FOUND, tell a
 * missing file (STATUS_OBJECT_NAME_NOT_FOUND) from a file under a missing
 * directory (STATUS_OBJECT_PATH_NOT_FOUND). The POSIX backend used to answer
 * NAME_NOT_FOUND for both, since ENOENT covers both, and left the Win32 error
 * the bridge prints at 0. A title can branch on the status, so the two hosts
 * must agree. Attribute queries answer NAME_NOT_FOUND for both on both
 * backends today, and stay that way.
 *
 * Cross-platform: Win32 backend on Windows and Proton, POSIX elsewhere.
 */
#include "kernel.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#include <sys/stat.h>
#endif

/* Provided by the generated title; nothing here calls a guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

/* kernel_file.c; the bridge declares it the same way. */
uint32_t xbox_LastFileError(void);

static int failures;

static void check(int ok, const char *what, unsigned got)
{
    printf("  %-62s %s", what, ok ? "PASS" : "FAIL");
    if (!ok) printf(" -- got 0x%08X", got);
    putchar('\n');
    if (!ok) failures++;
}

static void ansi(XBOX_ANSI_STRING *s, XBOX_OBJECT_ATTRIBUTES *oa, const char *path)
{
    s->Length = (USHORT)strlen(path);
    s->MaximumLength = (USHORT)(s->Length + 1);
    s->Buffer = (PCHAR)path;
    oa->RootDirectory = NULL;
    oa->ObjectName = s;
    oa->Attributes = 0x40;
}

static NTSTATUS open_read(const char *path)
{
    XBOX_ANSI_STRING name;
    XBOX_OBJECT_ATTRIBUTES oa;
    XBOX_IO_STATUS_BLOCK ios;
    HANDLE h = NULL;
    ansi(&name, &oa, path);
    return xbox_NtCreateFile(&h, 0x80100080u /* GENERIC_READ|SYNC|READ_ATTR */, &oa, &ios,
                             NULL, 0, 1 /* share read */, XBOX_FILE_OPEN, 0x60);
}

static NTSTATUS query(const char *path)
{
    XBOX_ANSI_STRING name;
    XBOX_OBJECT_ATTRIBUTES oa;
    XBOX_FILE_NETWORK_OPEN_INFORMATION info;
    ansi(&name, &oa, path);
    return xbox_NtQueryFullAttributesFile(&oa, &info);
}

#if defined(_WIN32)
/* The console's answers (kernel lab v9, fs.status). Win32 backend only: the
 * POSIX backend does not follow them yet. */
#define RW_ACCESS  0xC0110000u  /* GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE|DELETE */
#define DIR_ACCESS 0x00100001u  /* FILE_LIST_DIRECTORY|SYNCHRONIZE */
#define SHARE_ALL  7u
#define OPT_FILE   0x60u        /* FILE_SYNCHRONOUS_IO_NONALERT|FILE_NON_DIRECTORY_FILE */
#define OPT_DIR    0x21u        /* FILE_SYNCHRONOUS_IO_NONALERT|FILE_DIRECTORY_FILE */

static NTSTATUS nt_open(const char *path, ULONG access, ULONG share, ULONG disp,
                        ULONG opts, HANDLE *out, ULONG *info)
{
    XBOX_ANSI_STRING name;
    XBOX_OBJECT_ATTRIBUTES oa;
    XBOX_IO_STATUS_BLOCK ios;
    HANDLE h = NULL;
    NTSTATUS st;
    ansi(&name, &oa, path);
    ios.Status = (NTSTATUS)0xDEADBEEF;
    ios.Information = 0xDEADBEEF;
    st = xbox_NtCreateFile(&h, access, &oa, &ios, NULL, 0, share, disp, opts);
    if (info) *info = (ULONG)ios.Information;
    if (out) *out = NT_SUCCESS(st) ? h : NULL;
    else if (NT_SUCCESS(st)) xbox_NtClose(h);
    return st;
}

static void make(const char *path, const char *text)
{
    HANDLE h;
    XBOX_IO_STATUS_BLOCK ios;
    if (NT_SUCCESS(nt_open(path, RW_ACCESS, SHARE_ALL, XBOX_FILE_OVERWRITE_IF, OPT_FILE, &h, NULL))) {
        xbox_NtWriteFile(h, NULL, NULL, NULL, &ios, (PVOID)text, (ULONG)strlen(text), NULL);
        xbox_NtClose(h);
    }
}

static void create_information(void)
{
    ULONG info;
    NTSTATUS st;
    printf("create Information\n");
    make("D:\\info.txt", "abc");
    st = nt_open("D:\\info.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_FILE, NULL, &info);
    check(st == 0 && info == 1, "FILE_OPEN_IF, existing: FILE_OPENED", info);
    st = nt_open("D:\\info-new1.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_FILE, NULL, &info);
    check(st == 0 && info == 2, "FILE_OPEN_IF, new: FILE_CREATED", info);
    st = nt_open("D:\\info.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_OVERWRITE, OPT_FILE, NULL, &info);
    check(st == 0 && info == 3, "FILE_OVERWRITE, existing: FILE_OVERWRITTEN", info);
    st = nt_open("D:\\info.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_OVERWRITE_IF, OPT_FILE, NULL, &info);
    check(st == 0 && info == 3, "FILE_OVERWRITE_IF, existing (now empty): 3", info);
    st = nt_open("D:\\info-new2.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_OVERWRITE_IF, OPT_FILE, NULL, &info);
    check(st == 0 && info == 2, "FILE_OVERWRITE_IF, new: FILE_CREATED", info);
    st = nt_open("D:\\info.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_SUPERSEDE, OPT_FILE, NULL, &info);
    check(st == 0 && info == 3, "FILE_SUPERSEDE, existing: 3, as on the console", info);
    st = nt_open("D:\\info-new3.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_SUPERSEDE, OPT_FILE, NULL, &info);
    check(st == 0 && info == 2, "FILE_SUPERSEDE, new: FILE_CREATED", info);
    st = nt_open("D:\\info-dir", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, NULL, &info);
    check(st == 0 && info == 2, "folder FILE_OPEN_IF, new: FILE_CREATED", info);
    st = nt_open("D:\\info-dir", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, NULL, &info);
    check(st == 0 && info == 1, "folder FILE_OPEN_IF, existing: FILE_OPENED", info);
}

static void error_codes(void)
{
    HANDLE h, h2;
    NTSTATUS st;
    XBOX_IO_STATUS_BLOCK ios;
    char buf[4] = "abc";
    printf("error codes\n");
    make("D:\\err.txt", "abc");
    st = nt_open("D:\\err.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_CREATE, OPT_FILE, NULL, NULL);
    check(st == (NTSTATUS)0xC0000035, "FILE_CREATE, existing: OBJECT_NAME_COLLISION", (unsigned)st);
    st = nt_open("D:\\err-missing.txt", RW_ACCESS, SHARE_ALL, XBOX_FILE_OVERWRITE, OPT_FILE, NULL, NULL);
    check(st == (NTSTATUS)0xC0000034, "FILE_OVERWRITE, missing: OBJECT_NAME_NOT_FOUND", (unsigned)st);

    st = nt_open("D:\\err.txt", 0x80100000u, 0, XBOX_FILE_OPEN, OPT_FILE, &h, NULL);
    check(st == 0, "open, share none", (unsigned)st);
    st = nt_open("D:\\err.txt", 0x80100000u, SHARE_ALL, XBOX_FILE_OPEN, OPT_FILE, NULL, NULL);
    check(st == (NTSTATUS)0xC0000043, "second open: SHARING_VIOLATION", (unsigned)st);
    st = xbox_NtWriteFile(h, NULL, NULL, NULL, &ios, buf, 3, NULL);
    check(st == (NTSTATUS)0xC0000022, "write on a read handle: ACCESS_DENIED", (unsigned)st);
    xbox_NtClose(h);

    st = nt_open("D:\\err.txt", 0x40100000u, SHARE_ALL, XBOX_FILE_OPEN, OPT_FILE, &h2, NULL);
    check(st == 0, "open, write only", (unsigned)st);
    st = xbox_NtReadFile(h2, NULL, NULL, NULL, &ios, buf, 3, NULL);
    check(st == (NTSTATUS)0xC0000022, "read on a write handle: ACCESS_DENIED", (unsigned)st);
    xbox_NtClose(h2);

    st = xbox_NtReadFile((HANDLE)(uintptr_t)0x00BADBADu, NULL, NULL, NULL, &ios, buf, 3, NULL);
    check(st == (NTSTATUS)0xC0000008, "read on a bad handle: INVALID_HANDLE", (unsigned)st);
}

static void files_and_folders(void)
{
    ULONG info;
    NTSTATUS st;
    printf("files and folders\n");
    make("D:\\ff.txt", "abc");
    nt_open("D:\\ff-dir", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, NULL, NULL);
    st = nt_open("D:\\ff-dir", 0x80100000u, SHARE_ALL, XBOX_FILE_OPEN, OPT_FILE, NULL, NULL);
    check(st == (NTSTATUS)0xC00000BA, "folder opened as a file: FILE_IS_A_DIRECTORY", (unsigned)st);
    st = nt_open("D:\\ff.txt", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN, OPT_DIR, NULL, NULL);
    check(st == (NTSTATUS)0xC0000103, "file opened as a folder: NOT_A_DIRECTORY", (unsigned)st);
    st = nt_open("D:\\ff-dir", DIR_ACCESS, SHARE_ALL, XBOX_FILE_CREATE, OPT_DIR, NULL, NULL);
    check(st == (NTSTATUS)0xC0000035, "FILE_CREATE, existing folder: OBJECT_NAME_COLLISION", (unsigned)st);
    st = nt_open("D:\\ff-dir", 0x80100000u, SHARE_ALL, XBOX_FILE_OPEN, 0x20, NULL, &info);
    check(st == 0 && info == 1, "folder opened with neither option: opens", (unsigned)st);
}

static NTSTATUS scan(HANDLE d, const char *mask, ULONG len, BOOLEAN restart, ULONG *info)
{
    static unsigned char buf[0x200];
    XBOX_IO_STATUS_BLOCK ios;
    XBOX_ANSI_STRING m;
    NTSTATUS st;
    if (mask) {
        m.Length = (USHORT)strlen(mask);
        m.MaximumLength = (USHORT)(m.Length + 1);
        m.Buffer = (PCHAR)mask;
    }
    ios.Information = 0xDEADBEEF;
    st = xbox_NtQueryDirectoryFile(d, NULL, NULL, NULL, &ios, buf, len,
                                   XboxFileDirectoryInformation, mask ? &m : NULL, restart);
    if (info) *info = (ULONG)ios.Information;
    return st;
}

static void directory_scans(void)
{
    HANDLE d, f;
    ULONG info, header = (ULONG)offsetof(XBOX_FILE_DIRECTORY_INFORMATION, FileName);
    NTSTATUS st;
    int n;
    printf("directory scans\n");
    nt_open("D:\\scan-empty", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, &d, NULL);
    st = scan(d, "*", 0x200, FALSE, NULL);
    check(st == (NTSTATUS)0xC000000F, "empty folder, first call: NO_SUCH_FILE", (unsigned)st);
    st = scan(d, NULL, 0x200, FALSE, NULL);
    check(st == (NTSTATUS)0x80000006, "... second call: NO_MORE_FILES", (unsigned)st);
    st = scan(d, NULL, 0x200, TRUE, NULL);
    check(st == (NTSTATUS)0x80000006, "... restart: NO_MORE_FILES", (unsigned)st);
    xbox_NtClose(d);

    nt_open("D:\\scan", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, NULL, NULL);
    make("D:\\scan\\one.txt", "1");
    make("D:\\scan\\two.txt", "2");
    nt_open("D:\\scan", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN, OPT_DIR, &d, NULL);
    for (n = 0; scan(d, NULL, 0x200, FALSE, NULL) == 0 && n < 10; n++)
        ;
    check(n == 2, "listing: two entries", (unsigned)n);
    st = scan(d, NULL, 0x200, FALSE, NULL);
    check(st == (NTSTATUS)0x80000006, "after the end: NO_MORE_FILES, not a new listing", (unsigned)st);
    st = scan(d, NULL, 0x200, TRUE, NULL);
    check(st == 0, "restart: lists again", (unsigned)st);
    xbox_NtClose(d);

    nt_open("D:\\scan", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN, OPT_DIR, &d, NULL);
    st = scan(d, "none*", 0x200, FALSE, NULL);
    check(st == (NTSTATUS)0xC000000F, "pattern matching nothing: NO_SUCH_FILE", (unsigned)st);
    st = scan(d, NULL, 0x200, FALSE, NULL);
    check(st == (NTSTATUS)0x80000006, "... next call keeps the pattern: NO_MORE_FILES", (unsigned)st);
    xbox_NtClose(d);

    nt_open("D:\\scan", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN, OPT_DIR, &d, NULL);
    st = scan(d, "one.txt", header + 2, FALSE, &info);
    check(st == (NTSTATUS)0x80000005 && info == header,
          "name does not fit: BUFFER_OVERFLOW, header only", (unsigned)st);
    xbox_NtClose(d);

    nt_open("D:\\scan\\one.txt", 0x80100000u, SHARE_ALL, XBOX_FILE_OPEN, OPT_FILE, &f, NULL);
    st = scan(f, "*", 0x200, FALSE, NULL);
    check(st == (NTSTATUS)0xC000000D, "a file handle: INVALID_PARAMETER", (unsigned)st);
    xbox_NtClose(f);
}

static NTSTATUS delete_path(const char *path)
{
    XBOX_ANSI_STRING name;
    XBOX_OBJECT_ATTRIBUTES oa;
    ansi(&name, &oa, path);
    return xbox_NtDeleteFile(&oa);
}

static int exists(const char *path)
{
    return NT_SUCCESS(nt_open(path, 0x00100080u /* SYNCHRONIZE|READ_ATTRIBUTES */,
                              SHARE_ALL, XBOX_FILE_OPEN, 0x20, NULL, NULL));
}

static void deleting(void)
{
    HANDLE h;
    NTSTATUS st;
    XBOX_IO_STATUS_BLOCK ios;
    XBOX_FILE_DISPOSITION_INFORMATION disp;
    printf("deleting\n");
    nt_open("D:\\del-dir", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, NULL, NULL);
    make("D:\\del-dir\\in.txt", "x");
    nt_open("D:\\del-empty", DIR_ACCESS, SHARE_ALL, XBOX_FILE_OPEN_IF, OPT_DIR, NULL, NULL);
    st = delete_path("D:\\del-dir");
    check(st == 0 && exists("D:\\del-dir"), "NtDeleteFile, folder with a file: success, kept", (unsigned)st);
    st = delete_path("D:\\del-empty");
    check(st == 0 && exists("D:\\del-empty"), "NtDeleteFile, empty folder: success, kept", (unsigned)st);

    nt_open("D:\\del-dir", DIR_ACCESS | 0x10000u, SHARE_ALL, XBOX_FILE_OPEN, OPT_DIR, &h, NULL);
    disp.DeleteFile = TRUE;
    st = xbox_NtSetInformationFile(h, &ios, &disp, sizeof disp, XboxFileDispositionInformation);
    xbox_NtClose(h);
    check(st == (NTSTATUS)0xC0000101 && exists("D:\\del-dir"),
          "disposition, folder with a file: DIRECTORY_NOT_EMPTY", (unsigned)st);
    nt_open("D:\\del-empty", DIR_ACCESS | 0x10000u, SHARE_ALL, XBOX_FILE_OPEN, OPT_DIR, &h, NULL);
    st = xbox_NtSetInformationFile(h, &ios, &disp, sizeof disp, XboxFileDispositionInformation);
    xbox_NtClose(h);
    check(st == 0 && !exists("D:\\del-empty"), "disposition, empty folder: deleted", (unsigned)st);

    make("D:\\del.txt", "x");
    nt_open("D:\\del.txt", 0x80100000u, 1 /* share read */, XBOX_FILE_OPEN, OPT_FILE, &h, NULL);
    st = delete_path("D:\\del.txt");
    check(st == (NTSTATUS)0xC0000043, "NtDeleteFile, file open without delete sharing: SHARING_VIOLATION",
          (unsigned)st);
    xbox_NtClose(h);
    st = delete_path("D:\\del.txt");
    check(st == 0 && !exists("D:\\del.txt"), "... once closed: deleted", (unsigned)st);
}
#endif

int main(int argc, char **argv)
{
    char root[512], adx[600];
    NTSTATUS st;

    /* argv[1]: write the report there (Proton drops a console exe's stdout) */
    if (argc > 1 && !freopen(argv[1], "w", stdout)) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
#if defined(_WIN32)
    {
        char tmp[MAX_PATH];
        GetTempPathA(MAX_PATH, tmp);
        unsigned n = 0;
        /* Wine reuses process ids from one run to the next, so the id
         * alone can name a directory an earlier run left behind. */
        do snprintf(root, sizeof root, "%sfilestatus-%lu-%u", tmp, (unsigned long)GetCurrentProcessId(), n);
        while (!CreateDirectoryA(root, NULL) && ++n < 1000);
        if (n == 1000) return 2;
        snprintf(adx, sizeof adx, "%s\\adx", root);
        CreateDirectoryA(adx, NULL);
    }
#else
    {
        char tmpl[] = "/tmp/filestatusXXXXXX";
        if (!mkdtemp(tmpl)) return 2;
        snprintf(root, sizeof root, "%s", tmpl);
        snprintf(adx, sizeof adx, "%s/adx", root);
        mkdir(adx, 0755);
    }
#endif
    xbox_path_init(root, root);

    printf("failed open status\n");
    st = open_read("D:\\adx\\music_TITLE.adx");
    check((uint32_t)st == 0xC0000034u, "missing file, directory present: NAME_NOT_FOUND", (unsigned)st);
    check(xbox_LastFileError() == 2u, "... and win32 err 2 (ERROR_FILE_NOT_FOUND)", xbox_LastFileError());
    st = open_read("D:\\media\\event\\CLIP0001.BIN");
    check((uint32_t)st == 0xC000003Au, "missing directory: PATH_NOT_FOUND", (unsigned)st);
    check(xbox_LastFileError() == 3u, "... and win32 err 3 (ERROR_PATH_NOT_FOUND)", xbox_LastFileError());

    printf("attribute query status (unchanged)\n");
    st = query("D:\\adx\\music_TITLE.adx");
    check((uint32_t)st == 0xC0000034u, "missing file: NAME_NOT_FOUND", (unsigned)st);
    st = query("D:\\media\\event\\CLIP0001.BIN");
    check((uint32_t)st == 0xC0000034u, "missing directory: NAME_NOT_FOUND too", (unsigned)st);

#if defined(_WIN32)
    create_information();
    error_codes();
    files_and_folders();
    directory_scans();
    deleting();
#endif

    printf("%s (%d failure%s)\n", failures ? "FAILED" : "OK", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
