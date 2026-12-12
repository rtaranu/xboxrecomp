# File calls: what the console answers

What the console's kernel returns from the file calls a title branches on,
measured with the kernel lab title (`ogxbox-kernel-lab`, v9, the `fs.*`
lines) on a v1.4 console with kernel 5101, and what the toolkit does.
The Win32 backend of `src/kernel/kernel_file.c` and the bridges in
`kernel_bridge.c` follow it; section 3 lists what does not.

## 1. What the console does

**Opening** (`NtCreateFile`, `NtOpenFile`):

| Case | Status | `IoStatus.Information` |
|---|---|---|
| Opened an existing file or folder | 0 | 1 (FILE_OPENED) |
| Created one | 0 | 2 (FILE_CREATED) |
| Overwrote one (FILE_OVERWRITE, FILE_OVERWRITE_IF, and FILE_SUPERSEDE too) | 0 | 3 (FILE_OVERWRITTEN) |
| Missing file | 0xC0000034 | not written |
| A folder in the path missing, or a file in its place | 0xC000003A | not written |
| FILE_OVERWRITE on a missing file | 0xC0000034 | not written |
| FILE_CREATE on an existing file or folder | 0xC0000035 | not written |
| A folder opened with FILE_NON_DIRECTORY_FILE | 0xC00000BA | not written |
| A file opened with FILE_DIRECTORY_FILE | 0xC0000103 | not written |
| Sharing refused | 0xC0000043 | not written |

A folder opened with neither option opens.

**The status block.** A call that fails with an error status (0xCxxxxxxx)
writes nothing in the caller's `IO_STATUS_BLOCK`, sets no event and queues
no APC. Success and warnings (`NO_MORE_FILES`, `BUFFER_OVERFLOW`) are
written.

**Reading:**

- At or past the end of a file: 0xC0000011 at once, on any handle.
- Read access missing: 0xC0000022; a bad handle: 0xC0000008.
- On an asynchronous handle (no `FILE_SYNCHRONOUS_IO_*`): a read with no
  offset, or with `FILE_USE_FILE_POINTER_POSITION` (-2), fails at once with
  0xC000000D; the file position stays 0 whatever is read. A read the
  cache can answer returns `SUCCESS` with its event already set; an
  uncached one (`FILE_NO_INTERMEDIATE_BUFFERING`) returns `PENDING`, and
  several complete in the order they were issued.

**Directory scans** (`NtQueryDirectoryFile`):

- The first call on a handle that matches nothing: 0xC000000F
  (`NO_SUCH_FILE`), status block not written.
- After the last entry, every call returns 0x80000006 (`NO_MORE_FILES`)
  until a restart. The first call's pattern is kept; later calls without
  one do not widen it. A restart that matches nothing also answers
  `NO_MORE_FILES`.
- A buffer that holds the 0x40-byte header but not the name: 0x80000005,
  Information 0x40, no part of the name. One shorter than the header (8
  bytes) gets the whole entry and success.
- A file handle: 0xC000000D.
- Entries come in the order they were created.

**Deleting:**

- `NtDeleteFile` on a folder, empty or not, returns success and leaves it
  in place. A folder is deleted through a handle opened with `DELETE` and
  `FileDispositionInformation`, which fails with 0xC0000101 if anything is
  in it.
- `NtDeleteFile` on a file another handle holds without delete sharing:
  0xC0000043.
- A file deleted while open can still be opened by name until its last
  handle closes; then it is gone.

**Renaming** into a missing folder: 0xC000003A.

## 2. What the toolkit does

Since branch `console-fs` (seven commits on 13ab687e), the kernel lab's
run against the toolkit (r6) matches every `fs.*` line of the console's
results except those in section 3. Each case has a check in
`tests/kernel_file_status` (Win32), `tests/kernel_directory` or
`tests/kernel_io_apc`.

- `Information` comes from what the host open did: `ERROR_ALREADY_EXISTS`
  after `OPEN_ALWAYS` or `CREATE_ALWAYS` says the file was there.
- Host errors map through `win32_file_status()`.
- `FILE_OVERWRITE` opens the existing file and truncates it, since
  `TRUNCATE_EXISTING` needs `GENERIC_WRITE` and fails with
  `ERROR_INVALID_PARAMETER` even on a missing file.
- A file opened as a folder is refused, except a partition's backing
  image (`PartitionN.img`), which still opens its containing folder for
  free-space queries.
- A directory search stays with its handle until `NtClose`, so the end and
  the pattern outlive the last entry. A full table (64 searches) takes back
  a finished one.
- The asynchronous read rules apply under `RECOMP_ASYNC_IO` (on for every
  game through static-cling's defaults), as the rest of the asynchronous
  handling does.

## 3. Differences left

- **Order of a listing.** Windows lists alphabetically on NTFS and keeps no
  creation order. Sorting by creation time would still be a guess for
  files copied in from a disc, and changes what every title sees.
- **Opening a file deleted while open.** Windows removes the name at once:
  the open returns 0xC0000034 where the console opens it. Matching it means
  tracking delete-pending files in the toolkit.
- **A read the cache can answer** returns `PENDING` here and `SUCCESS` on
  the console. Both are correct answers for a title; the read is complete
  and the event set either way.
- **The POSIX backend** (Linux, macOS) has none of section 2: it cannot be
  built or tested on the machine these were made on.
- **`NtOpenFile`** does not note asynchronous handles, so a read on a
  handle opened that way follows the synchronous rules. Not measured on the
  console.
- **Writes** on an asynchronous handle with no offset are not measured and
  are left as they were.
