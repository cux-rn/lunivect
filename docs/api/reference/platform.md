# Module `platform`

Generated from the headers below; do not edit.

## `lunivect/collate.h`

Lunivect Platform - strings in the order of a language (RFC-0042 section 7).
SPDX-License-Identifier: MIT

@stability experimental

#### `LnvCollator`

```c
typedef struct LnvCollator LnvCollator;
```

```c
#define LNV_COLLATE_DIGITS_AS_TEXT 0x1u   /* "10" before "2"; without it numbers are ordered by their value (Windows: up to 19 digits) */
#define LNV_COLLATE_MAX_BYTES      1024u  /* the language decides by this much of a string; see lnv_collator_compare */
```

#### `LnvCollatorDesc`

```c
typedef struct LnvCollatorDesc {
    uint32_t size;                 /* = sizeof(LnvCollatorDesc) */
    uint32_t flags;                /* LNV_COLLATE_* */
    const char *language;          /* BCP 47: "zh-CN", "de". NULL: what the user has set in the system. Pass the language of
                                    * the user interface if it has its own */
    const LnvAllocator *allocator; /* NULL: lnv_default_allocator(). Must be usable from every thread that sorts */
    LnvPlatform *platform;         /* Android: needed, for access to Java. Not used elsewhere */
} LnvCollatorDesc;
```

@stability experimental

#### `lnv_collator_desc_default`

```c
LNV_INLINE LnvCollatorDesc lnv_collator_desc_default(void)
;
```

Return a descriptor with `size` set and the rest 0 or NULL. @stability experimental

#### `lnv_collator_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_collator_create(const LnvCollatorDesc *desc, LnvCollator **out_collator);
```

Prepare to order strings as people who read this language expect: Chinese (zh-CN) by pinyin, German with the umlauts
next to their letters. The order is that of the system. It differs between systems, between their versions and with what
the user has installed, so use it to show lists, and never store a result or rely on it in a file.
Where the system has no data for the language, the order is that of lnv_str_cmp_natural (Linux; see
lnv_collator_has_language), or the one the system has for all languages (Windows). After LNV_EVENT_LOCALE_CHANGED make
a new one if `language` was NULL.
@thread any-thread (Android: platform-thread)
@param desc NULL = defaults.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: `language` is not a language tag), LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_IO. Android also: LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION (`platform` is missing or not one of an
        activity).
@ownership Caller owns `*out_collator` (NULL after an error) and destroys it with lnv_collator_destroy. Copies `language`,
           borrows `platform` during the call. The allocator must outlive the collator.
@stability experimental

#### `lnv_collator_destroy`

```c
LNV_API void lnv_collator_destroy(LnvCollator *collator);
```

Accepts NULL. No other thread may still use it. @thread any-thread @ownership Consumes `collator`. @return None. @stability experimental

#### `lnv_collator_has_language`

```c
LNV_API bool lnv_collator_has_language(const LnvCollator *collator);
```

False if the system has no data for the language and the order is that of lnv_str_cmp_natural. Windows, macOS, iOS and
Android do not tell: always true there.
@thread any-thread
@ownership Borrows `collator`.
@return See above; false for NULL.
@stability experimental

#### `lnv_collator_compare`

```c
LNV_API int lnv_collator_compare(const LnvCollator *collator, LnvStr a, LnvStr b);
```

Compare two strings, for example to insert one into a sorted list. For a whole list use lnv_collator_sort, which is
several times as fast. Strings that the language counts as equal are ordered by lnv_str_cmp_natural, so 0 means
identical. Beyond LNV_COLLATE_MAX_BYTES only that function decides. Invalid UTF-8 is ordered in some way, always the same.
@thread any-thread; several threads may use one collator at the same time.
@ownership Borrows everything. Allocates for long strings; on macOS, iOS and Android always.
@return <0, 0 or >0. For a NULL collator, and when lnv_collator_sort would fail, the result of lnv_str_cmp_natural.
@stability experimental

#### `lnv_collator_sort`

```c
LNV_API LnvResult lnv_collator_sort(const LnvCollator *collator, const LnvStr *items, uint32_t count,
                                    uint32_t *out_order, uint32_t *out_rank);
```

Order a list. Blocks: 100 000 names take some 50 to 100 ms, so give long lists to a job.
@param out_order Room for `count`: out_order[0] is the index of the first string, and so on. May be NULL.
@param out_rank  Room for `count`: out_rank[i] is the place of items[i]; identical strings have the same. May be NULL, but
                 not both. Comparing two ranks is comparing the strings: use them in a LnvTableSortCmpFn, or when there
                 is a second column to sort by.
@thread any-thread; several threads may use one collator at the same time.
@ownership Borrows everything; writes the outputs. After an error they are untouched.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the system refused a text).
@stability experimental

## `lunivect/folders.h`

Lunivect Platform - the well-known folders of the user, and the trash (RFC-0039 section 8).
SPDX-License-Identifier: MIT

Paths are UTF-8 as in lunivect/core/files.h: '/' on every system, any length up to LNV_FS_MAX_PATH_BYTES.

@stability experimental

#### `LnvFolder`

```c
typedef uint32_t LnvFolder;
```

```c
#define LNV_FOLDER_CONFIG     1u    /* settings of the application */
#define LNV_FOLDER_DATA       2u    /* everything else it keeps: databases, downloaded models */
#define LNV_FOLDER_CACHE      3u    /* can be deleted at any time */
#define LNV_FOLDER_TEMP       4u
#define LNV_FOLDER_HOME       5u
#define LNV_FOLDER_DESKTOP    6u
#define LNV_FOLDER_DOCUMENTS  7u
#define LNV_FOLDER_DOWNLOADS  8u
#define LNV_FOLDER_MUSIC      9u
#define LNV_FOLDER_PICTURES   10u
#define LNV_FOLDER_VIDEOS     11u
#define LNV_FOLDER_PROGRAM    12u   /* where the executable is; macOS: the Resources folder of the application bundle */
```

#### `lnv_folder_path`

```c
LNV_API LnvResult lnv_folder_path(LnvPlatform *platform, LnvFolder folder, const char *app_id, LnvStrBuf *out);
```

Path of a well-known folder: absolute, with '/', none at the end. The folder may not exist yet; before writing to
CONFIG, DATA or CACHE call lnv_fs_make_dir with LNV_FS_PARENTS | LNV_FS_PRIVATE.
Linux: DESKTOP to VIDEOS are what the user has set in user-dirs.dirs. Android has CONFIG, DATA, CACHE and TEMP only;
use a file dialog for the files of the user. iOS has those, PROGRAM, and HOME and DOCUMENTS of the application alone: the
user sees DOCUMENTS in "Files" if the Info.plist allows it (UIFileSharingEnabled, LSSupportsOpeningDocumentsInPlace).
@thread any-thread (Android: platform-thread)
@param platform Needed on Android only; may be NULL elsewhere.
@param app_id   As in LnvSingleInstanceDesc ("com.example.player"): 1 to 128 letters, digits, '.', '_' and '-', no '.' at
                the end, and no name that Windows reserves ("con", "con.x"). CONFIG, DATA and CACHE get a folder of this
                name (not on Android: there they belong to the application already); ignored for the others.
@return LNV_OK, LNV_ERR_NOT_FOUND (the user has no such folder), LNV_ERR_UNSUPPORTED (this system has none),
        LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (the path is not valid Unicode), LNV_ERR_LIMIT_EXCEEDED (it is
        longer than LNV_FS_MAX_PATH_BYTES), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO. Android also: LNV_ERR_WRONG_THREAD,
        LNV_ERR_PRECONDITION (`platform` is not one of an activity).
@ownership Borrows `platform` and `app_id`; replaces the text in `out`, which is empty after a failure.
@stability experimental

#### `lnv_move_to_trash`

```c
LNV_API LnvResult lnv_move_to_trash(const char *path);
```

Move a file, a link (not what it leads to) or a folder with everything in it to the trash of the user. Never deletes for
good: where there is no trash, or it does not take this, it returns LNV_ERR_UNSUPPORTED and leaves the file alone; the
application can then ask the user. That is so for: Android and iOS; many network drives; Flatpak and Snap when
org.freedesktop.portal.Trash is unavailable, declines, or cannot take the entry (such as a symbolic link, or a folder on
Snap where O_PATH descriptors are rejected); a file or folder larger than the whole trash; what is in the trash already.
In Flatpak and Snap, a read-only regular file cannot be opened read-write as the portal requires and returns
LNV_ERR_ACCESS_DENIED. Windows also: a
user who has turned the recycle bin off; a removable drive; a name in the path that ends with '.' or ' '; on many
volumes a path of more than 259 characters.
Linux: only what the trash itself lists counts as in it already. A file in a folder that is there is taken out of that
folder, and without the records in the folder "info" the user cannot restore anything: do not pass paths in there.
Shows no dialog. Windows: Explorer cannot undo it, but the user can restore the file from the recycle bin.
@thread any-thread (blocks)
@return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (another program uses it, or
        something is mounted there), LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: the root of a volume),
        LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FS_MAX_PATH_BYTES), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
@ownership Borrows `path`.
@stability experimental

## `lunivect/fs_watch.h`

Lunivect Platform - cross-platform directory watcher (RFC-0035, T5-OPUS-S).
SPDX-License-Identifier: MIT

Lives in Lunivect::Platform (so macOS FSEvents/CoreServices never leaks into Core-only targets)
while accepting only LnvContext* (no window or LnvPlatform required).

How to keep a list of the files in step with the folder: lnv_fs_watch_add(), then read the folder, then apply the
events of lnv_fs_watch_poll() in the order they come:

  CREATED, MODIFIED   The entry exists now: add it if it is not in the list, and read it again. CREATED can come
                      twice for the same path, and for something that was already found when the folder was read.
  REMOVED             Remove the entry and everything below it. Ignore it if the path is not in the list: a file
                      that came and went between two polls is reported as REMOVED only.
  RENAMED             Remove `path` and what is below it, then move `old_path` and everything below it to `path`.
                      If MODIFIED is set as well, read it again. If `old_path` is not in the list, treat the event
                      like CREATED.
  ATTR                Attributes, permissions or times have changed, not the contents. Can be ignored, unless the
                      application could not read something before: now it may be able to.
  OVERFLOW            Events were lost, or their order is not certain: read the whole folder again. The events
                      that follow are newer than the OVERFLOW. While files change faster than the application can
                      read them, this can come again and again; wait for a moment before reading.
  ROOT_GONE           The folder itself was deleted, moved away or unmounted. No more events come for this id. It
                      still counts for LNV_FS_WATCH_MAX_ROOTS until lnv_fs_watch_remove().

Do not call lnv_fs_watch_poll() until the folder has been read to the end: after add, after an OVERFLOW, and also if
another thread does it, or opens every file (tags of music, for example). The watcher takes the call as a sign that
the application is done. Until then it reports renames as REMOVED and CREATED or MODIFIED, because it cannot know
which of the two names the application comes across. A RENAMED that comes too early would leave the contents of one
file under the name of another. The same goes for what an event says is to be read: read it before the next call.

One event can have several of these bits. `is_dir` can be 0 for a directory in REMOVED and RENAMED events, so look
for entries below the path in any case. A directory that appears (or is moved in from outside) is
reported with everything in it, the directory first; the application does not have to list it.

Differences between the systems:
  - macOS has no RENAMED: the old path is reported as REMOVED, the new one as CREATED or MODIFIED.
  - Windows and macOS: what changes in a directory that has just appeared can be reported before that directory's
    own contents, so an entry can come before the subdirectory it is in. That one follows.
  - Between lnv_fs_watch_add() or an OVERFLOW and the next lnv_fs_watch_poll(), renames come as REMOVED and
    CREATED or MODIFIED everywhere. The same can happen while a directory that has just appeared is being read.
  - Linux: RENAMED of a file always has MODIFIED as well.
  - Windows: that the watched folder itself was renamed or moved is only noticed when something changes inside it.
    While a folder is watched, the folders above it cannot be renamed. The hidden attribute only counts for the
    entry that has it, not for what is below; names that start with a dot hide everything below on all systems.
  - Linux: every directory needs one inotify watch (plus best-effort watches on ancestor directories so renaming an
    ancestor or deleting the root while held open reports ROOT_GONE), and every root needs one inotify instance
    (fs.inotify.max_user_watches and max_user_instances). If the watches run out while watching, OVERFLOW is
    reported and what is new in the directories without a watch is not; if an ancestor watch cannot be added
    (permissions or watch limit), add() still succeeds without ancestor detection. Changes on network file systems
    made by other computers are not reported.
  - Linux monitors /proc/self/mountinfo (POLLPRI) when readable so mounting a volume onto a watched subdirectory
    re-lists and watches the mounted volume; if /proc/self/mountinfo is unavailable, new mounts inside the root are
    not reported until re-added.
  - Names that are not valid UTF-8 (Windows: not valid UTF-16), and paths longer than 4096 bytes, are not
    reported. This is logged once per watcher.

@stability experimental

#### `LnvFsWatch`

```c
typedef struct LnvFsWatch LnvFsWatch;
```

#### `LnvFsWatchId`

```c
typedef uint32_t LnvFsWatchId; /* 0 = invalid */
```

#### `LnvFsWatchKind`

```c
typedef uint32_t LnvFsWatchKind;
```

```c
#define LNV_FS_WATCH_CREATED   (1u << 0) /* exists now (perhaps not for the first time); read it */
#define LNV_FS_WATCH_MODIFIED  (1u << 1) /* contents of a file changed; never set for directories */
#define LNV_FS_WATCH_REMOVED   (1u << 2) /* gone, with everything below; the path can be unknown to the caller */
#define LNV_FS_WATCH_RENAMED   (1u << 3) /* old_path -> path, with everything below; replaces what was at path */
#define LNV_FS_WATCH_ATTR      (1u << 4) /* metadata/permission/mtime change */
#define LNV_FS_WATCH_OVERFLOW  (1u << 5) /* events were lost or their order is unknown; caller MUST rescan */
#define LNV_FS_WATCH_ROOT_GONE (1u << 6) /* watched root directory deleted/unmounted/moved */
```

#### `LnvFsWatchFlags`

```c
typedef uint32_t LnvFsWatchFlags;
```

```c
#define LNV_FS_WATCH_RECURSIVE     (1u << 0) /* watch subdirectories recursively */
#define LNV_FS_WATCH_IGNORE_HIDDEN (1u << 1) /* best-effort skip dotfiles/hidden entries */
```

```c
#define LNV_FS_WATCH_MAX_ROOTS           64u
#define LNV_FS_WATCH_MAX_QUEUE_EVENTS    4096u
#define LNV_FS_WATCH_DEFAULT_DEBOUNCE_MS 50u
#define LNV_FS_WATCH_MAX_DEBOUNCE_MS     5000u
```

#### `LnvFsWatchEvent`

```c
typedef struct LnvFsWatchEvent {
    LnvFsWatchId watch_id;
    LnvFsWatchKind kind;        /* bitmask of LNV_FS_WATCH_* (merged during debounce) */
    uint32_t is_dir;            /* 1 if known to be a directory, 0 if file or unknown (REMOVED, RENAMED) */
    const char *path;           /* UTF-8 path relative to root with '/' separators; NULL for OVERFLOW/ROOT_GONE */
    const char *old_path;       /* non-NULL only for paired LNV_FS_WATCH_RENAMED; borrowed during poll */
    int64_t timestamp_ns;       /* monotonic host timestamp (lnv_time_now_ns) */
} LnvFsWatchEvent;
```

#### `LnvFsWatchWakeFn`

```c
typedef void (*LnvFsWatchWakeFn)(void *user);
```

Optional wake callback invoked from the watcher worker thread when pending events become
available (e.g. call `lnv_platform_wake(platform)`). It is not called again before the application calls
`lnv_fs_watch_poll`; events that poll leaves behind cause one more call when they are due.
SECURITY / DEADLOCK RULE: Must NOT lock UI/owner mutexes or call back into `LnvFsWatch`!

#### `LnvFsWatchDesc`

```c
typedef struct LnvFsWatchDesc {
    uint32_t size;              /* = sizeof(LnvFsWatchDesc) */
    uint32_t debounce_ms;       /* coalescing window (0 = no debounce, default 50 ms, max 5000 ms) */
    uint32_t max_queue_events;  /* 0 = LNV_FS_WATCH_MAX_QUEUE_EVENTS (64..65536) */
    LnvFsWatchWakeFn wake_fn;   /* optional thread-safe wake notification (called unlocked) */
    void *wake_user;
} LnvFsWatchDesc;
```

#### `lnv_fs_watch_desc_default`

```c
LNV_INLINE LnvFsWatchDesc lnv_fs_watch_desc_default(void)
;
```

Returns default watcher descriptor.
@thread any-thread
@ownership None.
@return Initialized LnvFsWatchDesc value.

#### `lnv_fs_watch_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_fs_watch_create(LnvContext *ctx, const LnvFsWatchDesc *desc,
                                                     LnvFsWatch **out_watch);
```

Creates a filesystem watcher bound to `ctx`. Uses at most one background worker thread
shared across all roots, lazily started when the first root is added via `lnv_fs_watch_add`.
@thread owner-thread
@ownership Caller owns `*out_watch` and must release it with `lnv_fs_watch_destroy`.
@return LNV_OK, LNV_ERR_UNSUPPORTED (on platforms without native watcher such as Android/iOS),
        LNV_ERR_WRONG_THREAD, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_fs_watch_destroy`

```c
LNV_API void lnv_fs_watch_destroy(LnvFsWatch *watch);
```

Stops the background thread, closes all OS handles, and releases all memory (NULL-safe).
Guarantees `wake_fn` will never be invoked after this function returns.
@thread owner-thread
@ownership Consumes `watch`.
@return None.

#### `lnv_fs_watch_add`

```c
LNV_API LnvResult lnv_fs_watch_add(LnvFsWatch *watch, const char *path_utf8,
                                   LnvFsWatchFlags flags, LnvFsWatchId *out_id);
```

Starts watching directory `path_utf8`. Rejects non-directory paths, unknown flag bits,
and duplicate active roots. Returns `LNV_ERR_LIMIT_EXCEEDED` when more than
`LNV_FS_WATCH_MAX_ROOTS` watches are active or a limit of the system is reached. On Linux these are the number of
watches and of inotify instances, one for each root. At that limit an add right after `lnv_fs_watch_remove` can fail
once, because the background thread closes the old instance a moment later; try again after 100 ms.
Read the folder after this call, not before, so that no change is missed. On Linux the call visits every
subdirectory (RECURSIVE), so it takes as long as listing them.
@thread owner-thread
@ownership Borrows `path_utf8`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED,
        LNV_ERR_ALREADY_EXISTS, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
        LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY (Windows: the folder was renamed again and again in the meantime),
        LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.

#### `lnv_fs_watch_remove`

```c
LNV_API void lnv_fs_watch_remove(LnvFsWatch *watch, LnvFsWatchId id);
```

Stops watching `id` and discards any not-yet-drained events belonging to `id`
(idempotent; safe with `id == 0`, already-removed id, or after `LNV_FS_WATCH_ROOT_GONE`).
@thread owner-thread
@ownership None.
@return None.

#### `lnv_fs_watch_poll`

```c
LNV_API LnvResult lnv_fs_watch_poll(LnvFsWatch *watch, LnvFsWatchEvent *out_events,
                                    uint32_t max_events, uint32_t *out_count,
                                    int64_t *out_next_deadline_ns);
```

Non-blocking drain of coalesced filesystem events whose debounce window has elapsed
(or immediately if `debounce_ms == 0` or `LNV_FS_WATCH_OVERFLOW` / `ROOT_GONE` occurred).
Writes up to `max_events` entries into `out_events`; string pointers remain valid until the
next `lnv_fs_watch_poll` or `lnv_fs_watch_destroy` call.
If `out_next_deadline_ns` is non-NULL, receives the monotonic deadline for the earliest
remaining debounced event (`INT64_MAX` if none; 0 if more events are ready now).
@thread owner-thread
@ownership Writes into caller-owned `out_events`; borrows string buffers owned by `watch`.
@return LNV_OK (even when `*out_count == 0`), LNV_ERR_WRONG_THREAD, or LNV_ERR_INVALID_ARGUMENT.

## `lunivect/hotkeys.h`

Lunivect Platform - global hotkeys: keys that reach the application also while another program has the focus (RFC-0042 section 5).
SPDX-License-Identifier: MIT

Windows, macOS and X11. In a Wayland session this is not done yet: every hotkey has the state LNV_ERR_UNSUPPORTED there.

@stability experimental

```c
#define LNV_HOTKEYS_MAX                  64u
#define LNV_HOTKEY_MAX_NAME_BYTES        64u
#define LNV_HOTKEY_MAX_DESCRIPTION_BYTES 256u
#define LNV_HOTKEY_MAX_TRIGGER_BYTES     128u   /* with the NUL */
```

#### `LnvHotkey`

```c
typedef struct LnvHotkey {
    uint32_t id;                 /* not 0, once in the list; comes back in LNV_EVENT_HOTKEY */
    LnvKey key;                  /* as in LnvKeyEventData. Letters, digits, punctuation, Space, Enter, Tab, Escape, Backspace
                                  * and Delete need CTRL, ALT or SUPER; others (F9, Print Screen) may be alone. Not a modifier key */
    LnvKeyMods mods;             /* LNV_MOD_SHIFT, _CTRL, _ALT, _SUPER; others are refused */
    const char *name;            /* "toggle-recording": A-Z a-z 0-9 - _, once in the list. Keep it the same in later versions:
                                  * a Wayland desktop remembers by it what the user has chosen */
    const char *description;     /* what it does, in the language of the user, UTF-8, not empty; a Wayland desktop shows it */
} LnvHotkey;
```

One hotkey of the list (array element, no `size`). @stability experimental

#### `LnvHotkeyState`

```c
typedef struct LnvHotkeyState {
    uint32_t size;               /* = sizeof(LnvHotkeyState) */
    LnvResult result;            /* LNV_OK: it works.
                                  * LNV_ERR_ALREADY_EXISTS: another program has it (Windows, X11), or this keyboard has the
                                  * character on the same key as that of another hotkey, as 1 and !.
                                  * LNV_ERR_ACCESS_DENIED: the user or the desktop refused it (Wayland).
                                  * LNV_ERR_BUSY: the desktop has not answered yet (Wayland).
                                  * LNV_ERR_UNSUPPORTED: the system does not take this key, the keyboard layout does not have it,
                                  * or the desktop has no hotkeys.
                                  * LNV_ERR_IO: any other failure; the log says which. */
    char trigger[LNV_HOTKEY_MAX_TRIGGER_BYTES];
                                 /* Wayland: the keys as the desktop names them, which may be others than asked for. "" there:
                                  * the desktop does not say, or the user has given it no keys; point to the settings of the
                                  * desktop. Always "" elsewhere */
} LnvHotkeyState;
```

Whether one hotkey works. @stability experimental

#### `lnv_hotkey_state_default`

```c
LNV_INLINE LnvHotkeyState lnv_hotkey_state_default(void)
;
```

Return a state with `size` set and the rest 0. @stability experimental

#### `lnv_platform_hotkeys_set`

```c
LNV_API LnvResult lnv_platform_hotkeys_set(LnvPlatform *platform, const LnvHotkey *hotkeys, uint32_t count);
```

Replace all global hotkeys of the application: they arrive as LNV_EVENT_HOTKEY also while another program has the focus.
Hotkeys that are in the old list too, with the same key, keep working without a gap. NULL and 0 remove all, which works
everywhere; lnv_platform_destroy does it as well. LNV_OK means that the list was taken: one hotkey can still fail alone,
see lnv_platform_hotkey_state. Set the same list again to try those once more that another program had.
A key is a character, wherever the keyboard layout has it; when the user changes the layout, the hotkeys move with it, and
LNV_EVENT_HOTKEYS_CHANGED comes if one of them works no more, or works now. If the user does that in another program, they
may move only when a window of this one gets a key next: on Windows those with punctuation.
Wayland (see above; when it is done): the desktop may show a dialog. Call it once after the start and when the user has
changed something, not more often; LNV_EVENT_HOTKEYS_CHANGED follows when the answer is there. LnvPlatformDesc::app_id
should be set.
Windows: Ctrl+Alt is AltGr on many keyboards and types letters there; F12 belongs to the debugger.
macOS: other programs can have the same hotkey, and all of them get it.
@thread platform-thread
@ownership Borrows `platform`; copies `hotkeys` and its strings before it returns.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (too many, or a string is too long),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the connection to the system failed), LNV_ERR_WRONG_THREAD,
        LNV_ERR_UNSUPPORTED (Android, iOS, the host backend, no display). After an error the old hotkeys stay.
@stability experimental

#### `lnv_platform_hotkey_state`

```c
LNV_API LnvResult lnv_platform_hotkey_state(const LnvPlatform *platform, uint32_t id, LnvHotkeyState *out_state);
```

Ask whether the hotkey with this id works, and with which keys.
@thread platform-thread
@ownership Borrows `platform`; writes `*out_state` within `out_state->size`. After an error it is untouched.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no such id in the list), LNV_ERR_WRONG_THREAD.
@stability experimental

## `lunivect/media_controls.h`

Lunivect Platform - system media controls (RFC-0031: Windows SMTC, Linux MPRIS2,
macOS/iOS Now Playing, Android MediaSession).
SPDX-License-Identifier: MIT

Zero dependency on Lunivect::Audio, Lunivect::Media, or Lunivect::Image.
Inbound OS commands are delivered strictly through LNV_EVENT_MEDIA_CONTROL on the
LnvPlatform event queue (no standalone callbacks).
@stability experimental

#### `LnvMediaControlCaps`

```c
typedef uint32_t LnvMediaControlCaps;
```

Supported transport control capability bits (RFC-0031 §2.1). @stability experimental

```c
#define LNV_MEDIA_CAP_PLAY        (1u << 0)
#define LNV_MEDIA_CAP_PAUSE       (1u << 1)
#define LNV_MEDIA_CAP_STOP        (1u << 2)
#define LNV_MEDIA_CAP_NEXT        (1u << 3)
#define LNV_MEDIA_CAP_PREVIOUS    (1u << 4)
#define LNV_MEDIA_CAP_SEEK        (1u << 5)
#define LNV_MEDIA_CAP_SET_RATE    (1u << 6)
#define LNV_MEDIA_CAP_SET_SHUFFLE (1u << 7)
#define LNV_MEDIA_CAP_SET_REPEAT  (1u << 8)
```

#### `LnvMediaControlsFlags`

```c
typedef uint32_t LnvMediaControlsFlags;
```

Behavior flags for LnvMediaControlsDesc (RFC-0031 §2.1). @stability experimental

```c
#define LNV_MEDIA_CONTROLS_AUTO_AUDIO_FOCUS (1u << 0) /* without effect: sound on Android and iOS does this by itself (RFC-0025 §8.5.2) */
```

#### `LnvMediaControlsDesc`

```c
typedef struct LnvMediaControlsDesc {
    uint32_t size;                /* = sizeof(LnvMediaControlsDesc) */
    const char *app_id;           /* reverse-DNS or desktop bus suffix (required, <= 128 B; unused for display identity on Win32 SMTC) */
    const char *display_name;     /* UTF-8 identity shown by OS (nullable, <= 128 B; unused for display identity on Win32 SMTC) */
    uint32_t flags;               /* LnvMediaControlsFlags */
    bool enable_bg_audio;         /* Android: plays on in the background, with org.lunivect.platform.LnvMediaPlaybackService in the manifest. iOS: the PLAYBACK session, unless the application has chosen one */
} LnvMediaControlsDesc;
```

Creation descriptor for LnvMediaControls (RFC-0031 §2.1). @stability experimental

#### `lnv_media_controls_desc_default`

```c
LNV_INLINE LnvMediaControlsDesc lnv_media_controls_desc_default(void)
;
```

Return default-initialized LnvMediaControlsDesc. @stability experimental

#### `LnvMediaMetadata`

```c
typedef struct LnvMediaMetadata {
    uint32_t size;                /* = sizeof(LnvMediaMetadata) */
    const char *title;            /* UTF-8, nullable, <= 512 B */
    const char *artist;           /* UTF-8, nullable, <= 512 B */
    const char *album;            /* UTF-8, nullable, <= 512 B */
    const char *track_id;         /* opaque stable id, nullable, <= 256 B */
    int64_t duration_ns;          /* <= 0 means unknown/live stream */
    const uint8_t *artwork_encoded; /* optional PNG/JPEG bytes (<= 4 MiB); XOR with rgba */
    size_t artwork_encoded_len;
    const uint8_t *artwork_rgba;  /* optional tightly packed straight RGBA8 (<= 1024x1024) */
    uint32_t artwork_width;
    uint32_t artwork_height;
} LnvMediaMetadata;
```

Now-playing track metadata and optional artwork (RFC-0031 §2.1). @stability experimental

#### `lnv_media_metadata_default`

```c
LNV_INLINE LnvMediaMetadata lnv_media_metadata_default(void)
;
```

Return default-initialized LnvMediaMetadata. @stability experimental

#### `LnvMediaTimeline`

```c
typedef struct LnvMediaTimeline {
    uint32_t size;                /* = sizeof(LnvMediaTimeline) */
    int64_t position_ns;          /* >= 0 */
    int64_t duration_ns;          /* <= 0 unknown */
    double  playback_rate;        /* finite, > 0 when playing */
    int64_t sampled_mono_ns;      /* from lnv_time_now_ns() for OS extrapolation */
} LnvMediaTimeline;
```

Playback position/rate snapshot for OS timeline extrapolation (RFC-0031 §2.1). @stability experimental

#### `lnv_media_timeline_default`

```c
LNV_INLINE LnvMediaTimeline lnv_media_timeline_default(void)
;
```

Return default-initialized LnvMediaTimeline. @stability experimental

#### `lnv_media_controls_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_media_controls_create(LnvPlatform *platform, LnvPlatformWindow *window,
                                                           const LnvMediaControlsDesc *desc,
                                                           LnvMediaControls **out);
```

Create a system media controls registration bound to `platform` (and optionally `window`).
On Windows desktop SMTC, `window == NULL` returns LNV_ERR_PRECONDITION, and the OS displays the
executable/AUMID identity rather than `app_id` / `display_name`.
Only one live registration per `platform` is allowed (a second returns LNV_ERR_BUSY).
On Linux, create never blocks the owner thread: missing bus address or an already-failed
connection returns LNV_ERR_UNSUPPORTED; while still connecting, create returns LNV_OK and
subsequent updates return LNV_ERR_IO (logged once) if the connection later fails.
On macOS and iOS there is one per process, made on the main thread; `window` may be NULL. iOS shows it on the lock screen once
the program has really been heard with the PLAYBACK session (see `enable_bg_audio`, lnv_platform_set_audio_session).
@thread owner thread
@ownership Caller owns `*out` and must destroy it with lnv_media_controls_destroy before `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_controls_destroy`

```c
LNV_API void lnv_media_controls_destroy(LnvMediaControls *mc);
```

Destroy a system media controls registration and discard any queued LNV_EVENT_MEDIA_CONTROL
events targeting `mc`. Accepts NULL.
@thread owner thread
@ownership Consumes `mc`.
@return None.
@stability experimental

#### `lnv_media_controls_set_state`

```c
LNV_API LnvResult lnv_media_controls_set_state(LnvMediaControls *mc,
                                               LnvMediaPlaybackState state,
                                               LnvMediaControlCaps caps);
```

Publish playback state and enabled transport capability bits.
Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
@thread owner thread
@ownership Borrows `mc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_controls_set_shuffle_repeat`

```c
LNV_API LnvResult lnv_media_controls_set_shuffle_repeat(LnvMediaControls *mc,
                                                        bool shuffle,
                                                        LnvMediaRepeatMode repeat);
```

Publish shuffle toggle and repeat mode (OFF / TRACK / ALL).
Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
@thread owner thread
@ownership Borrows `mc`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_controls_set_metadata`

```c
LNV_API LnvResult lnv_media_controls_set_metadata(LnvMediaControls *mc,
                                                  const LnvMediaMetadata *meta);
```

Publish now-playing metadata and optional cover artwork (encoded PNG/JPEG XOR straight RGBA8).
Passing NULL clears current metadata and artwork.
Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
@thread owner thread
@ownership Borrows `mc` and `meta` (strings and pixels are copied during the call).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_media_controls_set_timeline`

```c
LNV_API LnvResult lnv_media_controls_set_timeline(LnvMediaControls *mc,
                                                  const LnvMediaTimeline *timeline);
```

Publish playback position and rate for OS extrapolation.
Internally throttled to <= 1 Hz, flushing immediately when playback state/rate changes or
extrapolated drift exceeds 250 ms. `sampled_mono_ns` uses lnv_time_now_ns() domain.
Returns LNV_ERR_PRECONDITION if the bound window was already destroyed.
@thread owner thread
@ownership Borrows `mc` and `timeline`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
@stability experimental

## `lunivect/platform.h`

Lunivect Platform - windows, events, input methods, clipboard, file dialogs, displays (RFC-0002).
SPDX-License-Identifier: MIT

Backends: SDL3 (Windows, macOS, Linux X11/Wayland) and `host` (Embedded mode: the host pushes
events and owns the windows; no operating-system calls). A missing capability returns
LNV_ERR_UNSUPPORTED and is reported by lnv_platform_caps. Sizes and positions are in
device-independent pixels (DIP); content scale = pixels per DIP.

Threading: every function must be called on the thread that created the platform (SDL requires
the main thread for video), except lnv_platform_wake.
Ownership: the caller owns the platform and its windows; destroy windows before the platform,
the platform before its context.

@stability stable (except High-Precision Raw Input Channel section below: @stability experimental)

#### `LnvPlatform`

```c
typedef struct LnvPlatform LnvPlatform;
```

#### `LnvPlatformWindow`

```c
typedef struct LnvPlatformWindow LnvPlatformWindow;
```

#### `LnvDragDesc`

```c
typedef struct LnvDragDesc LnvDragDesc;
```

@stability experimental

#### `LnvAppMenuItem`

```c
typedef struct LnvAppMenuItem LnvAppMenuItem;
```

@stability experimental

```c
#define LNV_CLIPBOARD_MAX_MIME_TYPES   64u
#define LNV_CLIPBOARD_MAX_MIME_LEN     128u
#define LNV_CLIPBOARD_MAX_BYTES        (64u * 1024u * 1024u)
#define LNV_CLIPBOARD_MAX_LIST_FORMATS 256u
#define LNV_CLIPBOARD_MAX_LIST_BYTES   (32u * 1024u)
```

Multi-format MIME clipboard limits and item descriptor (RFC-0026 §3.1 / §3.3).
@stability experimental

#### `LnvClipboardItem`

```c
typedef struct LnvClipboardItem {
    const char *mime_type;      /* ASCII MIME (parameters allowed, e.g. "text/plain;charset=utf-8") */
    const uint8_t *data;        /* payload bytes; may be NULL when size == 0 */
    size_t size;                /* per-item and total <= LNV_CLIPBOARD_MAX_BYTES */
} LnvClipboardItem;
```

Single MIME format entry offered to `lnv_platform_clipboard_set_data` (RFC-0026 §3.3).
@stability experimental

#### `LnvPlatformBackend`

```c
typedef uint32_t LnvPlatformBackend;
```

```c
#define LNV_PLATFORM_BACKEND_AUTO 0u   /* SDL3 where it is built, Android on Android, iOS on iOS, otherwise host */
#define LNV_PLATFORM_BACKEND_SDL3 1u
#define LNV_PLATFORM_BACKEND_HOST 2u
#define LNV_PLATFORM_BACKEND_ANDROID 3u /* AGDK GameActivity + GameTextInput (RFC-0025 §2.1) */
#define LNV_PLATFORM_BACKEND_IOS 4u     /* UIKit + CAMetalLayer, in a program that starts with lnv_ios_main (RFC-0025 §2.1, §3.1.2) */
```

#### `LnvSystemTheme`

```c
typedef uint32_t LnvSystemTheme;
```

```c
#define LNV_THEME_UNKNOWN 0u
#define LNV_THEME_LIGHT 1u
#define LNV_THEME_DARK 2u
```

```c
#define LNV_LOCALE_MAX_TAGS    64u
#define LNV_LOCALE_MAX_BYTES   4096u
#define LNV_LOCALE_TAG_MAX_LEN 256u
```

Preferred locale list limits and text direction constants (RFC-0026 §6.1).
Direction values match `text.h` LNV_TEXT_DIRECTION_AUTO (0) / LTR (1) / RTL (2).
@stability experimental

#### `LnvLocaleTextDirection`

```c
typedef uint32_t LnvLocaleTextDirection;
```

```c
#define LNV_LOCALE_DIRECTION_AUTO 0u
#define LNV_LOCALE_DIRECTION_LTR  1u
#define LNV_LOCALE_DIRECTION_RTL  2u
```

#### `LnvSystemPrefsFlags`

```c
typedef uint32_t LnvSystemPrefsFlags;
```

System accessibility & appearance preferences snapshot (RFC-0026 §6.1).
@stability experimental

```c
#define LNV_SYS_PREF_HIGH_CONTRAST_KNOWN  0x1u
#define LNV_SYS_PREF_REDUCED_MOTION_KNOWN 0x2u
#define LNV_SYS_PREF_ACCENT_COLOR_KNOWN   0x4u
#define LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN 0x8u
#define LNV_SYS_PREF_FONT_SCALE_KNOWN 0x10u
```

#### `LnvSystemPrefs`

```c
typedef struct LnvSystemPrefs {
    uint32_t size;                    /* = sizeof(LnvSystemPrefs) */
    LnvSystemTheme theme;             /* default LNV_THEME_UNKNOWN */
    LnvSystemPrefsFlags known_mask;   /* default 0; bits indicate reliable OS queries */
    bool high_contrast;               /* default false */
    bool reduced_motion;              /* default false */
    LnvColor8 accent_color;           /* default {0,0,0,0}; sRGB straight-alpha (a=255) when KNOWN */
    bool reduced_transparency;        /* default false; no such setting on Android and Linux: never KNOWN there */
    float font_scale;                 /* default 1; how much larger the user wants text, 0.5 to 3: Android and iOS */
} LnvSystemPrefs;
```

System accessibility & appearance preferences snapshot (RFC-0026 §6.1).
@stability experimental

#### `lnv_system_prefs_default`

```c
LNV_INLINE LnvSystemPrefs lnv_system_prefs_default(void)
;
```

#### `LnvPlatformHostServices`

```c
typedef struct LnvPlatformHostServices {
    uint32_t size; /* = sizeof(LnvPlatformHostServices) (RFC-0021 §3.2) */
    void *user;
    LnvResult (*set_clipboard_text)(void *user, const char *utf8);
    /* Append the clipboard text (UTF-8) to `out`. */
    LnvResult (*get_clipboard_text)(void *user, LnvStrBuf *out);
    LnvResult (*set_cursor)(void *user, uint32_t window_id, LnvSystemCursor cursor);
    /*
     * Text input on/off and caret rectangle (DIP, window coordinates) for the IME candidate window.
     * While enabled, the application draws composition text from LNV_EVENT_TEXT_EDITING and the
     * system does not show a floating composition box; `caret` is at the composition caret with
     * full line height, and is updated by calling this again as the caret moves during composition.
     */
    LnvResult (*set_text_input)(void *user, uint32_t window_id, bool enabled, LnvRect caret);
    /* Optional multi-format MIME clipboard hooks (RFC-0026 §3.3; checked via LNV_DESC_HAS; default NULL). */
    LnvResult (*set_clipboard_data)(void *user, const LnvClipboardItem *items, uint32_t count); /* @stability experimental */
    /* Host allocates `*out_data` via `allocator` (must enforce `size <= max_bytes`, else LNV_ERR_LIMIT_EXCEEDED). */
    LnvResult (*get_clipboard_data)(void *user, const char *mime_type, const LnvAllocator *allocator,
                                    size_t max_bytes, uint8_t **out_data, size_t *out_size);
    bool (*has_clipboard_format)(void *user, const char *mime_type);
    LnvResult (*list_clipboard_formats)(void *user, LnvStrBuf *out_nul_separated, uint32_t *out_count);
    LnvResult (*clear_clipboard)(void *user);
    /* Optional system preferences & locale hooks (RFC-0026 §3.3 / §6.1; default NULL). */
    LnvResult (*get_system_prefs)(void *user, LnvSystemPrefs *out_prefs); /* @stability experimental */
    LnvResult (*get_preferred_locales)(void *user, LnvStrBuf *out_nul_separated, uint32_t *out_count);
    /* Host starts/cancels an outgoing drag with platform-assigned `drag_id`; completes by pushing
     * LNV_EVENT_DRAG_OUT_COMPLETE (window_id == 0). */
    LnvResult (*start_drag)(void *user, uint32_t window_id, const LnvDragDesc *desc, uint64_t drag_id); /* @stability experimental */
    LnvResult (*cancel_drag)(void *user, uint64_t drag_id);
    /* Optional extended soft-keyboard text input hook (RFC-0025 §5.2; default NULL falls back to set_text_input). */
    LnvResult (*set_text_input_ex)(void *user, uint32_t window_id, const LnvTextInputConfig *cfg); /* @stability experimental */
    /* Optional native global app-menu hooks (RFC-0026 §3.3 / §7.2; default NULL).
     * Platform passes the authoritative candidate `menu_epoch` (= current + 1) to `set_app_menu`;
     * host binds it to created items and echoes it when pushing LNV_EVENT_APP_MENU_ACTIVATED. */
    LnvResult (*set_app_menu)(void *user, const LnvAppMenuItem *top_menus, uint32_t count, uint64_t menu_epoch); /* @stability experimental */
    LnvResult (*set_app_menu_item_state)(void *user, uint32_t item_id, bool enabled, bool checked);
} LnvPlatformHostServices;
```

Embedded mode: what the host does for Lunivect (host backend). Set `size = sizeof(LnvPlatformHostServices)`
(or use lnv_platform_host_services_init()). Each callback is optional; a missing one makes the
matching function return LNV_ERR_UNSUPPORTED. Called on the platform's thread.

#### `lnv_platform_host_services_init`

```c
LNV_INLINE LnvPlatformHostServices lnv_platform_host_services_init(void)
;
```

#### `LnvPlatformDesc`

```c
typedef struct LnvPlatformDesc {
    uint32_t size;                    /* = sizeof(LnvPlatformDesc) */
    LnvPlatformBackend backend;
    const LnvPlatformHostServices *host;   /* host backend: optional, copied */
    const char *app_name;             /* optional: shown by some desktops; copied */
    const char *app_id;               /* optional, copied: as in LnvSingleInstanceDesc ("com.example.player"). Linux: the name of
                                       * the .desktop file; without it a Wayland desktop may refuse global hotkeys, and it shows
                                       * the window without the icon of the application. Not used elsewhere. @stability experimental */
} LnvPlatformDesc;
```

#### `lnv_platform_desc_default`

```c
LNV_INLINE LnvPlatformDesc lnv_platform_desc_default(void)
;
```

#### `LnvEventTimeSource`

```c
typedef uint32_t LnvEventTimeSource;
```

Where event timestamps come from (LnvPlatformCaps::event_time).

```c
#define LNV_EVENT_TIME_RECEIVED 0u    /* when the backend received the event */
#define LNV_EVENT_TIME_OS 1u          /* the operating system's input time */
#define LNV_EVENT_TIME_HOST 2u        /* whatever the host put in timestamp_ns */
```

#### `LnvPlatformCaps`

```c
typedef struct LnvPlatformCaps {
    LnvPlatformBackend backend;
    char backend_name[32];            /* "sdl3", "host" */
    char video_driver[32];            /* SDL3: "windows", "x11", "wayland", "cocoa"; host: "" */
    LnvEventTimeSource event_time;
    bool windows;                     /* lnv_platform_window_create works */
    bool clipboard;
    bool file_dialogs;
    bool cursors;
    bool text_input;
    bool fullscreen;
} LnvPlatformCaps;
```

#### `lnv_platform_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_create(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out_platform);
```

Create the platform layer. One SDL3 platform per process at a time (SDL keeps process state).
@param desc NULL = defaults (AUTO).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD,
        LNV_ERR_UNSUPPORTED (the backend is not built here, or the system has no usable display:
        the message says why), LNV_ERR_BUSY (another SDL3 platform exists).
@ownership Caller owns the platform; destroy it with lnv_platform_destroy.
@thread owner thread of `ctx`; becomes the platform's thread

#### `lnv_platform_destroy`

```c
LNV_API void lnv_platform_destroy(LnvPlatform *platform);
```

Destroys remaining windows (reported as leaks). Accepts NULL. @thread platform thread @ownership Consumes `platform`. @return None.

#### `lnv_platform_caps`

```c
LNV_API void lnv_platform_caps(const LnvPlatform *platform, LnvPlatformCaps *out_caps);
```

Copy platform capabilities into `*out_caps`. @thread platform thread @ownership Borrows `platform`; writes caller-owned `*out_caps`. @return None.

#### `LnvWindowMaterial`

```c
typedef uint32_t LnvWindowMaterial;
```

What the ground of a window is made of, named after what the window is for: the system decides how it looks (RFC-0054 §4).
@stability experimental

```c
#define LNV_WINDOW_MATERIAL_NONE      0u   /* what the application draws, and nothing under it */
#define LNV_WINDOW_MATERIAL_MAIN      1u   /* a main window (Windows 11: Mica; macOS: under a window) */
#define LNV_WINDOW_MATERIAL_TABBED    2u   /* a window with tabs in its title bar (Windows 11: Mica Alt; macOS: a title bar) */
#define LNV_WINDOW_MATERIAL_TRANSIENT 3u   /* a panel that comes and goes (Windows 11: Acrylic; macOS 26: glass, before: a popover) */
```

#### `LnvDisplayColor`

```c
typedef uint32_t LnvDisplayColor;
```

How many colours, and how much light, a display shows now (RFC-0055). @stability experimental

```c
#define LNV_DISPLAY_COLOR_UNKNOWN 0u    /* the system does not say; treated as SRGB */
#define LNV_DISPLAY_COLOR_SRGB    1u    /* ... or a display whose own colours the system does not correct */
#define LNV_DISPLAY_COLOR_WIDE    2u    /* more colours than sRGB, and the system converts to them */
#define LNV_DISPLAY_COLOR_HDR     3u    /* also brighter than the white of ordinary windows */
```

#### `LnvWindowDisplayColor`

```c
typedef struct LnvWindowDisplayColor {
    uint32_t size;                  /* = sizeof(LnvWindowDisplayColor) */
    LnvDisplayColor kind;
    float white;                    /* what the white of ordinary windows is in LNV_GPU_COLOR_SPACE_SCRGB_LINEAR; > 0 */
    float white_nits;               /* how bright that is; 0 = the system does not say */
    float headroom;                 /* how many times as bright as white the display can be now; >= 1 */
    float max_headroom;             /* ... and at best, with headroom granted; >= headroom */
} LnvWindowDisplayColor;
```

See lnv_platform_window_display_color. @stability experimental

#### `lnv_window_display_color_init`

```c
LNV_INLINE LnvWindowDisplayColor lnv_window_display_color_init(void)
;
```

An ordinary display. @stability experimental

#### `LnvPlatformCapsEx`

```c
typedef struct LnvPlatformCapsEx {
    uint32_t size;                    /* = sizeof(LnvPlatformCapsEx) */
    bool window_position;             /* get/set_position and client<->desktop transforms (false on Wayland) */
    bool window_icon;                 /* set_icon supported */
    bool window_always_on_top;        /* set_always_on_top supported */
    bool window_parent_modal;         /* parent / modal ownership supported */
    bool clipboard_mime;              /* multi-format MIME clipboard supported */
    bool outgoing_dnd;                /* outgoing OS drag-and-drop supported */
    bool tray;                        /* system tray supported */
    bool app_menu;                    /* native global application menu bar supported */
    bool system_prefs;                /* high-contrast / accent color / reduced-motion query supported */
    bool system_locale;               /* system locale query supported */
    /* Tail additions (RFC-0025 §2.1; @stability experimental). */
    bool multi_window;                /* desktop SDL3: true; Android / iOS: false (single native window) */
    bool window_insets;               /* Android / iOS: true (safe-area / cutout / gesture / IME insets) */
    bool haptics;                     /* true when trigger_haptic is supported on this platform/device */
    bool orientation;                 /* true when set_preferred_orientation is supported */
    bool back_intercept;              /* Android: true (system back & predictive back); desktop / iOS: false */
    /* Tail additions (RFC-0030 §3.2; @stability experimental). */
    bool window_transparent;          /* LNV_PLATFORM_WINDOW_TRANSPARENT supported */
    bool window_click_through;        /* lnv_platform_window_set_click_through supported */
    bool window_opacity;              /* lnv_platform_window_set_opacity supported */
    bool window_no_activate;          /* LNV_PLATFORM_WINDOW_NO_ACTIVATE supported */
    /* Tail additions (RFC-0003 Rev 2; @stability experimental). */
    bool window_background;           /* lnv_platform_window_set_background and the descriptor field work */
    bool resize_ahead;                /* lnv_platform_set_resize_ahead supported */
    /* Tail addition (RFC-0054 §4; @stability experimental). */
    uint32_t window_materials;        /* bit (1u << LNV_WINDOW_MATERIAL_...) of each that this system has; 0: none */
    /* Tail addition (RFC-0055; @stability experimental). */
    bool window_display_color;        /* lnv_platform_window_display_color can tell more than UNKNOWN */
} LnvPlatformCapsEx;
```

Extended desktop platform capabilities (RFC-0026 §2.1).
@stability experimental

#### `lnv_platform_caps_ex_default`

```c
LNV_INLINE LnvPlatformCapsEx lnv_platform_caps_ex_default(void)
;
```

Return default-initialized LnvPlatformCapsEx (`size = sizeof(LnvPlatformCapsEx)`, all flags false).
@stability experimental

#### `lnv_platform_caps_ex`

```c
LNV_API LnvResult lnv_platform_caps_ex(const LnvPlatform *platform, LnvPlatformCapsEx *out_caps);
```

Query extended platform capabilities into `*out_caps` (caller sets `out_caps->size`; RFC-0026 §2.1).
@thread platform-thread
@ownership Borrows `platform` and writes `*out_caps` (only fields within `out_caps->size`).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or size < sizeof(uint32_t)), or LNV_ERR_WRONG_THREAD.
        On error `*out_caps` is untouched.
@stability experimental

### Events

#### `lnv_platform_poll_event`

```c
LNV_API bool lnv_platform_poll_event(LnvPlatform *platform, LnvEvent *out);
```

Take the next event without blocking.
@ownership Borrows `platform`; writes caller-owned `*out` (string pointers valid until next poll/wait).
@return true and fills `out`, or false when there is none. Strings in the previous event
        become invalid. @thread platform thread

#### `lnv_platform_wait_event`

```c
LNV_API bool lnv_platform_wait_event(LnvPlatform *platform, int64_t timeout_ns, LnvEvent *out);
```

Wait up to `timeout_ns` (< 0 = forever, 0 = do not wait) for an event.
@ownership Borrows `platform`; writes caller-owned `*out` (string pointers valid until next poll/wait).
@return true with an event; false on timeout or after lnv_platform_wake.
@thread platform thread

#### `lnv_platform_wake`

```c
LNV_API void lnv_platform_wake(LnvPlatform *platform);
```

Make a waiting lnv_platform_wait_event return (or the next one return at once). @thread any-thread @ownership Borrows `platform`. @return None.

#### `lnv_platform_push_event`

```c
LNV_API LnvResult lnv_platform_push_event(LnvPlatform *platform, const LnvEvent *event);
```

Queue an event, delivered in order after those already queued. The host backend's input path;
also lets applications post LNV_EVENT_USER events. Strings are copied. A WINDOW_RESIZED or
WINDOW_SCALE_CHANGED event for a host window updates that window's size and scale when it is
delivered. A zero timestamp is replaced by the current time.
@ownership Borrows `platform`; copies event strings.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (type NONE, unknown window), LNV_ERR_OUT_OF_MEMORY.
@thread platform thread

#### `LnvPlatformLiveResizeFn`

```c
typedef void (*LnvPlatformLiveResizeFn)(void *user, LnvPlatform *platform, uint32_t window_id);
```

Live resize (RFC-0003, 09-frame-scheduling §8). While the operating system runs a modal loop for
a window (Windows: the user drags its border or title bar; macOS: live resize),
lnv_platform_poll_event and lnv_platform_wait_event do not return until the user lets go. The
platform then calls `fn` on the platform thread, about every 10 ms, so the window can be redrawn
at its new size. Inside `fn`, lnv_platform_poll_event returns the events received so far (the
new size among them) without asking the system for more, and lnv_platform_wait_event does not
wait. While a callback is set, the expose events of the modal loop are not queued. Backends
without modal loops (X11, Wayland, host) never call it. On macOS the border waits for `fn`, and what a Metal swapchain presents
in it is seen together with the new border.
On Windows and macOS lnv_platform_start_drag does not return either if the drag has LnvDragDesc.offer or .session (on Windows it never
does). The platform calls `fn` during such a drag, too, with the window that it comes from, every 4 to 15 ms, also while the mouse
rests; nothing has a new size then, and any window can want to be redrawn. The system waits for `fn`: before drawing, ask
lnv_gpu_swapchain_wait with a timeout of 0.
See lnv_platform_set_resize_ahead for calls that come before the border moves.
@param fn NULL turns it off.
@ownership Borrows `platform` and `user` until cleared or platform destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
@thread platform thread

#### `lnv_platform_set_live_resize_callback`

```c
LNV_API LnvResult lnv_platform_set_live_resize_callback(LnvPlatform *platform, LnvPlatformLiveResizeFn fn, void *user);
```

Register or clear the live-resize redraw callback. @thread platform thread @ownership Borrows `platform` and `user` until cleared or platform destroy. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.

#### `lnv_platform_set_resize_ahead`

```c
LNV_API LnvResult lnv_platform_set_resize_ahead(LnvPlatform *platform, bool enabled);
```

Call the live-resize callback also right before a dragged border moves (RFC-0003 Rev 2; off by
default). Events and lnv_platform_window_size / _pixel_size then report the size the window is about
to take while the window still has the old one, so a frame presented inside the callback usually
appears together with the new border instead of one or more frames after it (KI-300 has measurements).
The drag itself gets slower where presenting waits for vertical sync. Turn it on only if the swapchain
takes a size that differs from the window's, as D3D11 and D3D12 do; Vulkan and OpenGL ES surfaces
follow the window. LnvApp does this by itself. macOS does not support it and does not need it: see LnvPlatformLiveResizeFn. Nothing is called early while the system draws only an
outline (the "show window contents while dragging" setting is off).
@thread platform thread
@ownership Borrows `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED (only with
        `enabled`; see LnvPlatformCapsEx::resize_ahead).
@stability experimental

### Windows

#### `LnvPlatformWindowFlags`

```c
typedef uint32_t LnvPlatformWindowFlags;
```

```c
#define LNV_PLATFORM_WINDOW_RESIZABLE 0x1u
#define LNV_PLATFORM_WINDOW_HIDDEN 0x2u       /* create hidden; show with lnv_platform_window_show */
#define LNV_PLATFORM_WINDOW_BORDERLESS 0x4u
#define LNV_PLATFORM_WINDOW_FULLSCREEN 0x8u     /* borderless fullscreen on its display */
```

```c
#define LNV_PLATFORM_WINDOW_CUSTOM_CHROME 0x10u
```

No system title bar; hit test decides caption and buttons (RFC-0011 §15.2). @stability stable

```c
#define LNV_PLATFORM_WINDOW_NO_A11Y 0x20u
```

Disable automatic OS accessibility bridge attachment for this window (RFC-0017 §4.1). @stability stable

```c
#define LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP 0x40u
```

Keep window above regular windows (RFC-0026 §2.1). @stability experimental

```c
#define LNV_PLATFORM_WINDOW_MODAL 0x80u
```

Application-modal window; requires non-NULL `parent` at creation (RFC-0026 §2.1). @stability experimental

```c
#define LNV_PLATFORM_WINDOW_UTILITY 0x100u
```

Utility / floating tool window hint (RFC-0026 §2.1). @stability experimental

```c
#define LNV_PLATFORM_WINDOW_TRANSPARENT 0x200u
```

Per-pixel premultiplied alpha backing; required at creation on Windows (WS_EX_NOREDIRECTIONBITMAP) (RFC-0030 §3.1). @stability experimental

```c
#define LNV_PLATFORM_WINDOW_NO_ACTIVATE 0x400u
```

Do not steal keyboard focus on show/click (RFC-0030 §3.1): the program in front stays there, and keys go on to it. A text field in
such a window gets them after lnv_platform_window_raise (Windows, macOS). @stability experimental

#### `LnvPlatformWindowDesc`

```c
typedef struct LnvPlatformWindowDesc {
    uint32_t size;                    /* = sizeof(LnvPlatformWindowDesc) */
    const char *title;                /* UTF-8, copied */
    int32_t width, height;            /* DIP, > 0 */
    LnvPlatformWindowFlags flags;
    /* Host backend: the host's window. Required there, ignored by SDL3. */
    LnvNativeSurface host_surface;
    float host_scale;                 /* host backend: pixels per DIP; 0 = 1 */
    /* Tail extensions (RFC-0026 §2.1, read via LNV_DESC_HAS; @stability experimental). */
    LnvPlatformWindow *parent;        /* default NULL; non-owning parent window (required for MODAL) */
    int32_t min_width;                /* default 0 (DIP; 0 = unlimited) */
    int32_t min_height;               /* default 0 (DIP; 0 = unlimited) */
    int32_t max_width;                /* default 0 (DIP; 0 = unlimited) */
    int32_t max_height;               /* default 0 (DIP; 0 = unlimited) */
    /* Tail extension (RFC-0003 Rev 2; @stability experimental). */
    LnvColor8 background;             /* see lnv_platform_window_set_background; default a = 0 (none).
                                       * On 64-bit targets 4 padding bytes follow: the next tail field must
                                       * need more than 4 bytes or check for an older caller's garbage. */
} LnvPlatformWindowDesc;
```

#### `lnv_platform_window_desc_default`

```c
LNV_INLINE LnvPlatformWindowDesc lnv_platform_window_desc_default(void)
;
```

Return default-initialized LnvPlatformWindowDesc (RFC-0026 §2.1).
@stability experimental

#### `lnv_platform_window_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_window_create(LnvPlatform *platform, const LnvPlatformWindowDesc *desc,
                                                            LnvPlatformWindow **out_window);
```

Create a platform window.
@thread platform thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD.
@ownership Destroy with lnv_platform_window_destroy before the platform.

#### `lnv_platform_window_destroy`

```c
LNV_API void lnv_platform_window_destroy(LnvPlatformWindow *window);
```

Accepts NULL. Events already queued for it are dropped. @thread platform thread @ownership Consumes `window`. @return None.

#### `lnv_platform_window_id`

```c
LNV_API uint32_t lnv_platform_window_id(const LnvPlatformWindow *window);
```

Non-zero, unique among this platform's live windows; LnvEvent::window_id. @thread platform thread @ownership Borrows `window`. @return Window id or 0.

#### `lnv_platform_window_from_id`

```c
LNV_API LnvPlatformWindow *lnv_platform_window_from_id(LnvPlatform *platform, uint32_t id);
```

The live window with this id, or NULL. @thread platform thread @ownership Borrowed from `platform`. @return Window pointer or NULL.

#### `lnv_platform_window_size`

```c
LNV_API void lnv_platform_window_size(const LnvPlatformWindow *window, int32_t *out_width, int32_t *out_height);
```

Client-area size in DIP. @thread platform thread @ownership Borrows `window`; writes optional outputs. @return None.

#### `lnv_platform_window_pixel_size`

```c
LNV_API void lnv_platform_window_pixel_size(const LnvPlatformWindow *window, int32_t *out_width, int32_t *out_height);
```

Client-area size in pixels (what a swapchain needs). @thread platform thread @ownership Borrows `window`; writes optional outputs. @return None.

#### `lnv_platform_window_content_scale`

```c
LNV_API float lnv_platform_window_content_scale(const LnvPlatformWindow *window);
```

Pixels per DIP (1.0 at 100 %, 1.5 at 150 %, 2.0 on Retina). @thread platform thread @ownership Borrows `window`. @return Content scale factor.

#### `lnv_platform_window_native_surface`

```c
LNV_API LnvResult lnv_platform_window_native_surface(const LnvPlatformWindow *window, LnvNativeSurface *out_surface);
```

For GPU swapchains (lnv_gpu_swapchain_create). @thread platform thread @ownership Borrows `window`; writes borrowed native handles into `*out_surface`. @return LNV_OK, LNV_ERR_UNSUPPORTED.

#### `lnv_platform_native_display`

```c
LNV_API LnvResult lnv_platform_native_display(const LnvPlatform *platform, LnvNativeSurface *out_surface);
```

Query the platform's native display connection (fills only `kind` and `display`; `window`,
`window_id`, and `layer` are zeroed). Intended for `LnvGpuDeviceDesc::compatible_surface`
before creating a window (e.g. EGL on Wayland).
@thread platform thread
@ownership Borrows `platform` and writes `*out_surface`; handles remain owned by `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED.
@stability experimental

#### `lnv_platform_window_set_title`

```c
LNV_API LnvResult lnv_platform_window_set_title(LnvPlatformWindow *window, const char *title);
```

Set the window title (UTF-8, copied). @thread platform thread @ownership Borrows `window` and `title`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.

#### `lnv_platform_window_set_size`

```c
LNV_API LnvResult lnv_platform_window_set_size(LnvPlatformWindow *window, int32_t width, int32_t height);
```

Resize the client area (DIP); the RESIZED event follows. @thread platform thread @ownership Borrows `window`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.

#### `lnv_platform_window_show`

```c
LNV_API LnvResult lnv_platform_window_show(LnvPlatformWindow *window);
```

Show the window. @thread platform thread @ownership Borrows `window`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.

#### `lnv_platform_window_hide`

```c
LNV_API LnvResult lnv_platform_window_hide(LnvPlatformWindow *window);
```

Hide the window. @thread platform thread @ownership Borrows `window`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.

#### `lnv_platform_window_minimize`

```c
LNV_API LnvResult lnv_platform_window_minimize(LnvPlatformWindow *window);
```

Minimize `window` (state change arrives as LNV_EVENT_WINDOW_MINIMIZED; RFC-0011 §15.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `window`.
@thread platform thread
@stability stable

#### `lnv_platform_window_maximize`

```c
LNV_API LnvResult lnv_platform_window_maximize(LnvPlatformWindow *window);
```

Maximize `window` (state change arrives as LNV_EVENT_WINDOW_MAXIMIZED; RFC-0011 §15.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `window`.
@thread platform thread
@stability stable

#### `lnv_platform_window_restore`

```c
LNV_API LnvResult lnv_platform_window_restore(LnvPlatformWindow *window);
```

Restore `window` from minimized or maximized state (arrives as LNV_EVENT_WINDOW_RESTORED; RFC-0011 §15.2).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `window`.
@thread platform thread
@stability stable

#### `lnv_platform_window_is_maximized`

```c
LNV_API bool lnv_platform_window_is_maximized(const LnvPlatformWindow *window);
```

Return whether `window` is currently maximized (false on NULL, wrong thread, or unsupported backends; RFC-0011 §15.2).
@return true if `window` is maximized, false otherwise.
@ownership Borrows `window`.
@thread platform thread
@stability stable

#### `lnv_platform_window_set_fullscreen`

```c
LNV_API LnvResult lnv_platform_window_set_fullscreen(LnvPlatformWindow *window, bool fullscreen);
```

Toggle borderless fullscreen mode on the window's display. @thread platform thread @ownership Borrows `window`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.

#### `lnv_platform_window_set_text_input`

```c
LNV_API LnvResult lnv_platform_window_set_text_input(LnvPlatformWindow *window, bool enabled, LnvRect caret);
```

Start or stop text input (LNV_EVENT_TEXT_INPUT / LNV_EVENT_TEXT_EDITING) and report the caret
rectangle (DIP, window coordinates) for positioning the IME candidate window.

While enabled, the application draws the composition string itself from LNV_EVENT_TEXT_EDITING
events and the system does not show a floating composition window. `caret` is the rectangle at
the composition caret with its height set to the full line height so the candidate window opens
below the line without covering the composition text. Call again whenever the caret moves inside
the composition string to update the candidate window position.
@thread platform thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.

#### `lnv_platform_window_set_text_input_ex`

```c
LNV_API LnvResult lnv_platform_window_set_text_input_ex(LnvPlatformWindow *window,
                                                        const LnvTextInputConfig *cfg);
```

Extended text-input activation with soft-keyboard hints and nearby-cursor text mirror (RFC-0025 §5.1).
Existing `lnv_platform_window_set_text_input` remains ABI-stable.
@thread platform-thread
@ownership Borrows `window` and `cfg` (including `cfg->mirror_utf8`) for the duration of the call.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (mirror_len > 4096),
        LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@stability experimental

### Mobile Insets, Orientation & Haptics (RFC-0025 §4.2, §8.5.1, @stability experimental)

#### `LnvWindowInsets`

```c
typedef struct LnvWindowInsets {
    uint32_t size;           /* = sizeof(LnvWindowInsets) */
    float    safe_left;
    float    safe_top;
    float    safe_right;
    float    safe_bottom;
    float    ime_left;
    float    ime_top;
    float    ime_right;
    float    ime_bottom;
    float    gesture_left;
    float    gesture_right;
    float    gesture_bottom;
    bool     ime_visible;
    uint8_t  _pad[3];
} LnvWindowInsets;
```

Safe-area, soft-keyboard, and system-gesture insets for a window in DIP (RFC-0025 §4.2). @stability experimental

#### `lnv_window_insets_default`

```c
LNV_INLINE LnvWindowInsets lnv_window_insets_default(void)
;
```

Return default-initialized zeroed LnvWindowInsets. @stability experimental

#### `lnv_platform_window_get_insets`

```c
LNV_API LnvResult lnv_platform_window_get_insets(const LnvPlatformWindow *window,
                                                 LnvWindowInsets *out_insets);
```

Query current safe-area, soft-keyboard, and system-gesture insets for `window` (in DIP).
On desktop backends without cutouts/IME/gesture overlays, all values are 0 and `ime_visible = false`.
@thread platform-thread
@ownership Borrows `window`; writes into caller-owned `out_insets` within `out_insets->size`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or size < sizeof(uint32_t)), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `LnvScreenOrientation`

```c
typedef uint32_t LnvScreenOrientation;
```

Preferred screen orientation hint for mobile windows (RFC-0025 §8.5.1). @stability experimental

```c
#define LNV_ORIENTATION_UNSPECIFIED      0u
#define LNV_ORIENTATION_PORTRAIT         1u
#define LNV_ORIENTATION_LANDSCAPE        2u
#define LNV_ORIENTATION_SENSOR_PORTRAIT  3u
#define LNV_ORIENTATION_SENSOR_LANDSCAPE 4u
```

#### `LnvHapticKind`

```c
typedef uint32_t LnvHapticKind;
```

Tactile feedback impulse kind (RFC-0025 §8.5.1). @stability experimental

```c
#define LNV_HAPTIC_SELECTION 0u
#define LNV_HAPTIC_LIGHT     1u
#define LNV_HAPTIC_MEDIUM    2u
#define LNV_HAPTIC_HEAVY     3u
#define LNV_HAPTIC_SUCCESS   4u
#define LNV_HAPTIC_WARNING   5u
#define LNV_HAPTIC_ERROR     6u
```

#### `lnv_platform_window_set_preferred_orientation`

```c
LNV_API LnvResult lnv_platform_window_set_preferred_orientation(LnvPlatformWindow *window,
                                                                LnvScreenOrientation orientation);
```

Request preferred screen orientation for `window` (Android / iOS).
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (desktop), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_window_trigger_haptic`

```c
LNV_API LnvResult lnv_platform_window_trigger_haptic(LnvPlatformWindow *window,
                                                     LnvHapticKind kind);
```

Trigger a lightweight tactile feedback impulse on `window` (Android Vibrator / iOS UIFeedbackGenerator).
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (desktop / no haptic hardware), or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_window_set_cursor`

```c
LNV_API LnvResult lnv_platform_window_set_cursor(LnvPlatformWindow *window, LnvSystemCursor cursor);
```

Cursor shown while the pointer is over this window.
@thread platform thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED.
@stability stable

#### `LnvPlatformHitTestFn`

```c
typedef LnvWindowHit (*LnvPlatformHitTestFn)(void *user, uint32_t window_id, float x_dip, float y_dip);
```

Custom title-bar hit-test callback for LNV_PLATFORM_WINDOW_CUSTOM_CHROME windows (RFC-0011 §15.2).
Called on the platform thread from inside the OS hit test: must be fast and must not pump events.
Resize borders are handled by Platform without invoking this callback.
@stability stable

#### `lnv_platform_window_set_hit_test`

```c
LNV_API LnvResult lnv_platform_window_set_hit_test(LnvPlatformWindow *window, LnvPlatformHitTestFn fn, void *user);
```

Install or clear the custom title-bar hit-test callback for `window` (RFC-0011 §15.2).
`window` must have been created with LNV_PLATFORM_WINDOW_CUSTOM_CHROME; otherwise returns LNV_ERR_PRECONDITION.
@param fn NULL clears the callback (all non-border points report LNV_WINDOW_HIT_CLIENT).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED.
@ownership Borrows `window` and `user` until cleared or `window` is destroyed.
@thread platform thread
@stability stable

#### `LnvPlatformA11yGetObjectFn`

```c
typedef intptr_t (*LnvPlatformA11yGetObjectFn)(void *user, uint32_t window_id,
                                             uintptr_t wparam, intptr_t lparam);
```

Platform-native accessibility object query callback (Windows: invoked on WM_GETOBJECT when
`(LONG)lparam == (LONG)UiaRootObjectId`). Must run fast on the platform thread.
Return the platform LRESULT (e.g. return value of UiaReturnRawElementProvider), or 0 to fall
through to the default window procedure (RFC-0017 §4.1).
@thread platform thread
@stability stable

#### `lnv_platform_window_set_a11y_get_object`

```c
LNV_API LnvResult lnv_platform_window_set_a11y_get_object(LnvPlatformWindow *window,
                                                          LnvPlatformA11yGetObjectFn fn, void *user);
```

Install or clear the WM_GETOBJECT accessibility provider callback on `window` (RFC-0017 §4.1).
On Windows, installs/reuses the existing HWND subclass used for live-resize and custom chrome.
Returns LNV_ERR_UNSUPPORTED on non-Windows or host backends.
@param fn NULL clears the callback.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED.
@ownership Borrows `window` and `user` until cleared or `lnv_platform_window_destroy`.
@thread platform thread
@stability stable

### Extended Window Metadata & Mixed-DPI Coordinates (RFC-0026 §2.1-2.2, @stability experimental)

#### `LnvPlatformIcon`

```c
typedef struct LnvPlatformIcon {
    uint32_t width;                   /* pixels, 1..LNV_PLATFORM_MAX_ICON_DIM */
    uint32_t height;                  /* pixels, 1..LNV_PLATFORM_MAX_ICON_DIM */
    const uint8_t *rgba8;             /* width * height * 4 bytes, straight alpha */
} LnvPlatformIcon;
```

Window icon image entry (tightly packed straight-alpha RGBA8; RFC-0026 §2.1).
Array element struct without `size` (RFC-0021 §3).
@stability experimental

```c
#define LNV_PLATFORM_MAX_ICON_IMAGES 8u
```

@stability experimental

```c
#define LNV_PLATFORM_MAX_ICON_DIM    1024u
```

@stability experimental

```c
#define LNV_PLATFORM_MAX_ICON_BYTES  (16u * 1024u * 1024u)
```

@stability experimental

#### `lnv_platform_window_get_position`

```c
LNV_API LnvResult lnv_platform_window_get_position(const LnvPlatformWindow *window,
                                                   int32_t *out_x, int32_t *out_y);
```

Query window position in virtual desktop coordinates (RFC-0026 §2.1-2.2).
@thread platform-thread
@ownership Borrows `window`; writes optional `*out_x` / `*out_y` (at least one non-NULL).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Wayland / host),
        or LNV_ERR_IO. On error outputs are untouched.
@stability experimental

#### `lnv_platform_window_set_position`

```c
LNV_API LnvResult lnv_platform_window_set_position(LnvPlatformWindow *window, int32_t x, int32_t y);
```

Move window to `(x, y)` in virtual desktop coordinates (RFC-0026 §2.1-2.2).
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Wayland / host), or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_set_min_size`

```c
LNV_API LnvResult lnv_platform_window_set_min_size(LnvPlatformWindow *window,
                                                   int32_t min_w_dip, int32_t min_h_dip);
```

Set minimum client-area size in DIP (`0` clears that axis). Rejects negative values or `min > max` (RFC-0026 §2.1).
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (state unchanged), LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_set_max_size`

```c
LNV_API LnvResult lnv_platform_window_set_max_size(LnvPlatformWindow *window,
                                                   int32_t max_w_dip, int32_t max_h_dip);
```

Set maximum client-area size in DIP (`0` clears that axis). Rejects negative values or `max < min` (RFC-0026 §2.1).
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (state unchanged), LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_set_icon`

```c
LNV_API LnvResult lnv_platform_window_set_icon(LnvPlatformWindow *window,
                                               const LnvPlatformIcon *icons, uint32_t count);
```

Set multi-resolution window icons (`icons == NULL && count == 0` restores default icon; RFC-0026 §2.1).
Validates all images (count <= 8, each 1..1024, overflow-checked total bytes <= 16 MiB) before mutating.
@thread platform-thread
@ownership Borrows `window` and `icons`; pixels are deep-copied before return.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_set_always_on_top`

```c
LNV_API LnvResult lnv_platform_window_set_always_on_top(LnvPlatformWindow *window, bool on_top);
```

Toggle always-on-top state on `window` (RFC-0026 §2.1).
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_is_always_on_top`

```c
LNV_API bool lnv_platform_window_is_always_on_top(const LnvPlatformWindow *window);
```

Return whether `window` is currently always-on-top (RFC-0026 §2.1).
@thread platform-thread
@ownership Borrows `window`.
@return true if always-on-top; false on NULL, wrong thread, or unsupported backend.
@stability experimental

#### `lnv_platform_window_set_parent`

```c
LNV_API LnvResult lnv_platform_window_set_parent(LnvPlatformWindow *window,
                                                 LnvPlatformWindow *parent);
```

Set or clear (`parent == NULL`) parent ownership. Rejects self-parenting, cross-platform parents,
and ancestor cycles. Clearing `parent` automatically clears modal state first (RFC-0026 §2.1).
Destroying a parent window detaches surviving children (clearing their parent and modal state).
@thread platform-thread
@ownership Borrows `window` and `parent` (non-owning ownership link).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_set_modal`

```c
LNV_API LnvResult lnv_platform_window_set_modal(LnvPlatformWindow *window, bool modal);
```

Enable or disable application-modal behavior relative to `window`'s parent (RFC-0026 §2.1).
Enabling modal when `window` has no parent returns LNV_ERR_PRECONDITION.
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_WRONG_THREAD,
        LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_window_set_background`

```c
LNV_API LnvResult lnv_platform_window_set_background(LnvPlatformWindow *window, LnvColor8 color);
```

Set the colour the system shows inside `window` where nothing has been drawn yet: before the first
frame, and along the edges when a frame arrives later than an enlarged border (RFC-0003 Rev 2).
Without it those areas are black. Pass the colour the application clears its frames with. It applies
from the next time the system erases part of the window: to cover the time before the first frame,
use LnvPlatformWindowDesc::background or call this before showing the window.
`color.a == 0` removes the colour; any other alpha is treated as opaque. It has no effect on
LNV_PLATFORM_WINDOW_TRANSPARENT windows, where such areas show what is behind the window.
Supported on Windows, macOS (with a Metal swapchain), Linux X11, iOS, and Android (when LnvSystem
is present). Linux Wayland and the host backend return LNV_ERR_UNSUPPORTED.
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED (see
        LnvPlatformCapsEx::window_background; LnvPlatformWindowDesc::background is then ignored).
@stability experimental

#### `lnv_platform_window_set_click_through`

```c
LNV_API LnvResult lnv_platform_window_set_click_through(LnvPlatform *platform,
                                                      LnvPlatformWindow *window,
                                                      bool enabled);
```

Toggle whole-window cross-process pointer click-through at runtime (RFC-0030 §3.3).
Toggling back to false restores hit-testing / input region without losing CUSTOM_CHROME callbacks.
@thread owner thread
@ownership Borrows `platform` and `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO,
        LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_window_set_opacity`

```c
LNV_API LnvResult lnv_platform_window_set_opacity(LnvPlatform *platform,
                                                  LnvPlatformWindow *window,
                                                  float opacity);
```

Set whole-window opacity multiplier in [0.0f, 1.0f] (RFC-0030 §3.3).
Non-finite or out-of-[0, 1] values return LNV_ERR_INVALID_ARGUMENT without mutating window state.
On Windows transparent windows (`WS_EX_NOREDIRECTIONBITMAP`), opacity is applied on the
DirectComposition root visual without calling `SetLayeredWindowAttributes`; it takes visual
effect once an `LNV_GPU_ALPHA_PREMULTIPLIED` composition swapchain is bound (values set earlier
are buffered and applied on attach). Note that `LNV_GPU_PRESENT_IMMEDIATE` on composition
swapchains presents tear-free through DirectComposition.
@thread owner thread
@ownership Borrows `platform` and `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_IO,
        LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_window_set_material`

```c
LNV_API LnvResult lnv_platform_window_set_material(LnvPlatform *platform,
                                                   LnvPlatformWindow *window,
                                                   LnvWindowMaterial material,
                                                   bool dark);
```

Let the system draw the ground of `window` (RFC-0054 §4): it shows wherever the application draws nothing or something half
transparent, and under the title bar. The window must have been created with LNV_PLATFORM_WINDOW_TRANSPARENT, and its swapchain
with LNV_GPU_ALPHA_PREMULTIPLIED. One material can take the place of another at any time; with LNV_WINDOW_MATERIAL_NONE the
window is what it was, so an application that wants an opaque ground must draw one.

`dark` is whether the application draws light text on it: the material and the title bar of the system follow it and no longer the
setting of the system. The system shows a plain colour instead of the material by itself, for instance when the user has turned
transparency off, on battery, or while another window is active.

A window with LNV_PLATFORM_WINDOW_CUSTOM_CHROME gets the shadow and the round corners of an ordinary window with its first
material and keeps them. lnv_app does all this for LnvWindowDesc::material.
@thread owner thread
@ownership Borrows `platform` and `window`.
@return LNV_OK; LNV_ERR_INVALID_ARGUMENT (also an unknown material); LNV_ERR_UNSUPPORTED: this system does not have it (see
        LnvPlatformCapsEx::window_materials); LNV_ERR_PRECONDITION: the window is not transparent; LNV_ERR_IO: the system has
        refused; LNV_ERR_WRONG_THREAD. After an error the window has the material that it had. LNV_WINDOW_MATERIAL_NONE for a
        window without one is LNV_OK everywhere and does nothing.
@stability experimental

#### `lnv_platform_window_display_color`

```c
LNV_API LnvResult lnv_platform_window_display_color(LnvPlatform *platform, LnvPlatformWindow *window,
                                                    LnvWindowDisplayColor *out_color);
```

What the display that shows most of `window` can do now (RFC-0055). The first call also starts
LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED for this window: whenever a value has changed because the window is on another display or
the settings of the display are different. Ask again before each frame that depends on it. On Windows there is no message for the
brightness of ordinary windows on an HDR display; the function remembers the answer and looks no more than once a second. macOS, iOS
and Android move the headroom by themselves, in many small steps, with the light in the room and after it was asked for: there the
event comes when it is another one by more than 5 percent, and on macOS and iOS every call has the newest value. (No event for what a
call finds out by itself.) Android says HDR from version 15 on; before that, and with GLES3, there is only the wide gamut.
@param out_color `size` must be set (lnv_window_display_color_init); the rest is written, as far as `size` goes.
@thread owner thread
@ownership Borrows `platform` and `window`; writes caller-owned `*out_color`.
@return LNV_OK (also when the system does not say: kind LNV_DISPLAY_COLOR_UNKNOWN); LNV_ERR_INVALID_ARGUMENT;
        LNV_ERR_PRECONDITION or LNV_ERR_IO: the window is gone; LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_window_request_headroom`

```c
LNV_API LnvResult lnv_platform_window_request_headroom(LnvPlatform *platform, LnvPlatformWindow *window, bool wanted);
```

Say that `window` shows light above white, or that it does not any more (RFC-0055). Phones and Macs make the backlight brighter
for it, which costs power, so only while something needs it: they do so for a swapchain with LNV_GPU_COLOR_SPACE_SCRGB_LINEAR. iOS has
no message for the headroom, so this is also what makes the platform look for LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED while the window
stands still. Elsewhere this does nothing.
@thread owner thread
@ownership Borrows `platform` and `window`.
@return LNV_OK (also where there is nothing to ask for); LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION or LNV_ERR_IO: the window
        is gone; LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_window_display_id`

```c
LNV_API uint32_t lnv_platform_window_display_id(const LnvPlatformWindow *window);
```

Return the current display ID containing `window`'s center (matches LnvDisplayInfoEx::id; RFC-0026 §2.1).
@thread platform-thread
@ownership Borrows `window`.
@return Non-zero display ID, or `0u` on NULL, wrong thread, or unsupported/headless backend.
@stability experimental

#### `lnv_platform_window_client_to_desktop`

```c
LNV_API LnvResult lnv_platform_window_client_to_desktop(const LnvPlatformWindow *window,
                                                        float local_x_dip, float local_y_dip,
                                                        int32_t *out_desktop_x, int32_t *out_desktop_y);
```

Convert window-local DIP coordinates to integer virtual desktop coordinates (RFC-0026 §2.2).
Uses symmetric round-half-away-from-zero in double precision for positive and negative coordinates.
@thread platform-thread
@ownership Borrows `window`; writes optional `*out_desktop_x` / `*out_desktop_y` (at least one non-NULL).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or non-finite local_x_dip/local_y_dip),
        LNV_ERR_OVERFLOW (converted coordinate outside [INT32_MIN, INT32_MAX]),
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED (Wayland / host without position), or LNV_ERR_IO.
        On error outputs are untouched.
@stability experimental

#### `lnv_platform_window_desktop_to_client`

```c
LNV_API LnvResult lnv_platform_window_desktop_to_client(const LnvPlatformWindow *window,
                                                        int32_t desktop_x, int32_t desktop_y,
                                                        float *out_local_x_dip, float *out_local_y_dip);
```

Convert integer virtual desktop coordinates to window-local DIP coordinates (RFC-0026 §2.2).
@thread platform-thread
@ownership Borrows `window`; writes optional `*out_local_x_dip` / `*out_local_y_dip` (at least one non-NULL).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD,
        LNV_ERR_UNSUPPORTED (Wayland / host without position), or LNV_ERR_IO.
        On error outputs are untouched.
@stability experimental

### Clipboard

#### `lnv_platform_clipboard_set_text`

```c
LNV_API LnvResult lnv_platform_clipboard_set_text(LnvPlatform *platform, const char *utf8);
```

Set the UTF-8 clipboard text. On Wayland, copying requires window focus and a recent input serial (otherwise returns LNV_ERR_PRECONDITION). @thread platform thread @ownership Borrows `platform` and `utf8`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_PRECONDITION (inside LnvDataOffer.provide, or Wayland without focus/valid input serial), LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.

#### `lnv_platform_clipboard_get_text`

```c
LNV_API LnvResult lnv_platform_clipboard_get_text(LnvPlatform *platform, LnvStrBuf *out);
```

Append the clipboard's text to `out` (empty clipboard: nothing appended, LNV_OK). @thread platform thread @ownership Borrows `platform`; appends into caller-owned `out`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_PRECONDITION (inside LnvDataOffer.provide), LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO.

#### `lnv_platform_clipboard_set_data`

```c
LNV_API LnvResult lnv_platform_clipboard_set_data(LnvPlatform *platform,
                                                  const LnvClipboardItem *items, uint32_t count);
```

Offer one or more MIME formats to the system clipboard (RFC-0026 §3.3).
On Windows and macOS all items are written eagerly into the OS clipboard so contents persist
after `lnv_platform_destroy` or process exit; on Linux (X11/Wayland) data is served natively
(post-exit persistence depends on a clipboard manager on X11 and is not available in the Wayland
protocol). On Wayland, setting the clipboard requires window focus and a recent input serial;
calling while unfocused or when rejected by the compositor returns `LNV_ERR_PRECONDITION`.
Items with MIME `text/plain` (with or without `charset=utf-8`) must be valid UTF-8 with no
embedded NUL bytes (`LNV_ERR_INVALID_DATA`); all other MIME types are treated as raw bytes.
If both `text/plain` and `text/plain;charset=utf-8` are supplied in one call, they are treated
as the same plain-text format: byte-identical payloads are merged into one entry, while differing
payloads return `LNV_ERR_INVALID_ARGUMENT`.
On Windows `text/html` (UTF-8, a page or a part of one) is written as "HTML Format", and `text/uri-list` also as a list of
files if it names nothing but local files, so that other programs can use them (RFC-0040 §7.3).
@thread platform-thread
@ownership Borrows `platform` and `items`; all names and payloads are deep-copied before return.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, count == 0, invalid/duplicate MIME),
        LNV_ERR_INVALID_DATA (`text/plain` contains NUL or invalid UTF-8, or malformed `image/bmp`),
        LNV_ERR_LIMIT_EXCEEDED (> 64 formats or total > 64 MiB), LNV_ERR_OVERFLOW,
        LNV_ERR_BUSY (OS clipboard locked by another process), LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_PRECONDITION (inside LnvDataOffer.provide, or Wayland without focus/valid input serial),
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO (on LNV_ERR_IO after acquiring
        the OS clipboard, the clipboard may have been cleared to avoid leaving partial formats).
@stability experimental

#### `lnv_platform_clipboard_get_data`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_clipboard_get_data(LnvPlatform *platform, const char *mime_type,
                                                                 uint8_t **out_data, size_t *out_size);
```

Atomically read clipboard bytes for `mime_type` into memory allocated by `platform`'s allocator (RFC-0026 §3.3).
On Windows "HTML Format" is read as `text/html`: the whole page in UTF-8, or only the copied part if there is just an empty page
around it. Files that were copied in the Explorer are read as `text/uri-list` (RFC-0040 §7.3). What another program has written is
checked, but not trustworthy.
This can wait for the program that has the content, on Windows for up to 30 s; lnv_platform_clipboard_read_async does not.
@thread platform-thread
@ownership Borrows `platform` and `mime_type`. On LNV_OK, caller owns `*out_data` (NULL when
           `*out_size == 0`) and MUST release it via `lnv_platform_clipboard_free(platform, *out_data)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (format absent),
        LNV_ERR_INVALID_DATA (corrupt OS payload), LNV_ERR_LIMIT_EXCEEDED (payload > 64 MiB),
        LNV_ERR_BUSY (OS clipboard locked), LNV_ERR_TIMEOUT (the program that has the content does not answer),
        LNV_ERR_PRECONDITION (inside LnvDataOffer.provide), LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
        On error sets `*out_data = NULL` and `*out_size = 0` (when non-NULL).
@stability experimental

#### `lnv_platform_clipboard_free`

```c
LNV_API void lnv_platform_clipboard_free(LnvPlatform *platform, void *ptr);
```

Release a buffer returned by `lnv_platform_clipboard_get_data` or `lnv_platform_clipboard_get_image_rgba8`.
Accepts NULL (RFC-0026 §3.3).
@thread platform-thread
@ownership Consumes `ptr` (must have been allocated by `platform`).
@return None.
@stability experimental

#### `lnv_platform_clipboard_has_format`

```c
LNV_API bool lnv_platform_clipboard_has_format(LnvPlatform *platform, const char *mime_type);
```

Query whether `mime_type` is currently offered on the clipboard (RFC-0026 §3.3).
@thread platform-thread
@ownership Borrows `platform` and `mime_type`.
@return true if present; false if absent, NULL, invalid MIME, wrong thread, or unsupported backend.
@stability experimental

#### `lnv_platform_clipboard_list_formats`

```c
LNV_API LnvResult lnv_platform_clipboard_list_formats(LnvPlatform *platform,
                                                      LnvStrBuf *out_nul_separated,
                                                      uint32_t *out_count);
```

Append deduplicated MIME names (NUL-separated, capped at 256 formats / 32 KiB) to `out_nul_separated` (RFC-0026 §3.3).
@thread platform-thread
@ownership Borrows `platform`; appends to `out_nul_separated` and writes optional `*out_count`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_PRECONDITION (inside LnvDataOffer.provide),
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
        On error `out_nul_separated` is rolled back to its original length.
@stability experimental

#### `lnv_platform_clipboard_clear`

```c
LNV_API LnvResult lnv_platform_clipboard_clear(LnvPlatform *platform);
```

Clear all data from the clipboard and release any owned snapshot (RFC-0026 §3.3).
@thread platform-thread
@ownership Borrows `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_BUSY, LNV_ERR_WRONG_THREAD,
        LNV_ERR_PRECONDITION (inside LnvDataOffer.provide, or Wayland: content of another program while
        no window has the focus),
        LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_clipboard_set_offer`

```c
LNV_API LnvResult lnv_platform_clipboard_set_offer(LnvPlatform *platform, const LnvDataOffer *offer);
```

Put content on the clipboard that is made when somebody pastes it (RFC-0040 §7). Replaces the clipboard. Pasting can come
minutes later: what `offer->user` points to has to be the content of the moment of copying, not data that is still edited.

On Windows, Linux X11, and Linux Wayland `offer->provide` runs when a program asks for one of the types, inside
lnv_platform_poll_event / _wait_event (and on Windows any other call that talks to Windows); on Windows that program waits for
up to 30 s. While it runs, the functions of the clipboard and lnv_platform_start_drag return LNV_ERR_PRECONDITION, and closing a
window takes effect afterwards. If it fails, that program gets nothing, and the clipboard stays as it is. `offer->release` runs
as soon as nobody can ask any more: another program has copied something, the clipboard was set or cleared here, everything has
been made, or the platform was destroyed; lnv_platform_destroy first makes what has not been asked for on Windows and X11 (on
X11 via SAVE_TARGETS for up to ~1 s when a CLIPBOARD_MANAGER is running; without a manager on X11, and always on Wayland,
clipboard content is lost on exit unless the compositor copies it early). On Wayland, setting the clipboard requires focus and a
recent input serial (returns LNV_ERR_PRECONDITION if unfocused or rejected by the compositor, LNV_ERR_UNSUPPORTED if the
compositor lacks wl_seat or wl_data_device_manager). `offer->make_files` runs after `provide` when files are pasted; if it fails,
that offer has no files any more.

On macOS it is the same, with these differences. The system wants to know at once where files are, so `make_files` runs inside this
function; if it fails, the files are left out, and if there is nothing else, the clipboard does not change and its error is returned.
Another program that pastes waits as long as it takes. When another program has copied something, `release` runs in the next
lnv_platform_poll_event or _wait_event that is at least a second after the one before that has looked.

Elsewhere, and with the host backend, everything is made at once, and `release` runs before the function returns. Types that fail,
or pass 64 MiB together, are left out then; if none remains, the clipboard does not change and the first error is returned.
With a host that only has a clipboard for text, "text/plain" is copied.

If there are "text/plain" and "text/plain;charset=utf-8", only the first of them is asked for. "text/uri-list" is a list of files
for other programs on Windows and macOS only if it names nothing but local files. Small content that is there already is copied faster with
lnv_platform_clipboard_set_data.
@thread platform-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, no types, an invalid or repeated type), LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_PRECONDITION (inside `provide`, or Wayland without focus/valid input serial), LNV_ERR_BUSY (another program
        holds the clipboard), LNV_ERR_UNSUPPORTED (no clipboard: the host has none, Android, Wayland without seat/data device),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, or an error of `provide`.
@ownership Copies the type names; takes over `offer` on LNV_OK, else leaves it to the caller.
@stability experimental

#### `lnv_platform_clipboard_flush`

```c
LNV_API LnvResult lnv_platform_clipboard_flush(LnvPlatform *platform);
```

Make all content of the offer on the clipboard now, so that it stays when the program ends. Does nothing when the clipboard belongs
to somebody else. Types that fail, or pass 64 MiB together, are gone when the program ends; the others stay.
lnv_platform_destroy does the same, so this is for programs that end in another way, or that want to have it behind them.
@thread platform-thread (blocks while the content is made)
@return LNV_OK, LNV_ERR_UNSUPPORTED (Linux: on Wayland nothing can keep the content; on X11 no CLIPBOARD_MANAGER is running,
        so the clipboard content will be lost when the program exits), LNV_ERR_TIMEOUT (X11 clipboard manager did not finish
        SAVE_TARGETS in time), LNV_ERR_PRECONDITION (inside `provide`), LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO,
        LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
@ownership None.
@stability experimental

#### `LnvClipboardReadFn`

```c
typedef void (*LnvClipboardReadFn)(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size);
```

Gets what lnv_platform_clipboard_read_async has read. `result` is LNV_OK, or why there is no data: LNV_ERR_NOT_FOUND (the type is
not on the clipboard), LNV_ERR_TIMEOUT (the program that has it, or that holds the clipboard, takes too long),
LNV_ERR_LIMIT_EXCEEDED (more than 64 MiB), LNV_ERR_INVALID_DATA, LNV_ERR_CANCELLED, LNV_ERR_OUT_OF_MEMORY or LNV_ERR_IO.
`type` is what has been read; `data` (NULL if `size` is 0) is valid during the call. It may do everything but take events and
destroy the platform.
@stability experimental

#### `lnv_platform_clipboard_read_async`

```c
LNV_API LnvResult lnv_platform_clipboard_read_async(LnvPlatform *platform, const char *type,
                                                    LnvClipboardReadFn fn, void *user, uint64_t *out_read_id);
```

Read the clipboard without waiting for the program that has the content: `fn` runs exactly once, inside a later
lnv_platform_poll_event or _wait_event, also after lnv_platform_clipboard_cancel_read (LNV_ERR_CANCELLED) and when the platform is
destroyed. `type` may end in "/" + "*", such as "image/" + "*": the first type on the clipboard that fits is read.
Windows and iOS read on another thread, Linux X11 reads asynchronously over X11 selection/INCR events, and Linux Wayland reads
asynchronously over a non-blocking wl_data_offer pipe (5 s idle timeout, 30 s total cap, 64 MiB limit, without taking clipboard
ownership); elsewhere the content is read inside that later call, which can take as long as lnv_platform_clipboard_get_data. So on
macOS, where the clipboard must not be used on other threads, the call for events that runs `fn` waits while the program that has
the content makes it. On iOS the user is asked before a program reads what another one has copied: read only when they paste, and
ask with lnv_platform_clipboard_has_format, which does not read, whether there is something.
@thread platform-thread
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (more than 8 reads at once), LNV_ERR_UNSUPPORTED,
        LNV_ERR_PRECONDITION (inside LnvDataOffer.provide, or while the platform is destroyed), LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_WRONG_THREAD.
@ownership Copies `type`; borrows `user` until `fn` has run. `out_read_id` may be NULL.
@stability experimental

#### `lnv_platform_clipboard_cancel_read`

```c
LNV_API LnvResult lnv_platform_clipboard_cancel_read(LnvPlatform *platform, uint64_t read_id);
```

End a read early. Its `fn` still runs, with LNV_ERR_CANCELLED, inside a later lnv_platform_poll_event or _wait_event.
@thread platform-thread
@return LNV_OK, LNV_ERR_NOT_FOUND (it has already ended), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (inside
        LnvDataOffer.provide), LNV_ERR_WRONG_THREAD.
@ownership None.
@stability experimental

#### `LnvClipboardImage`

```c
typedef struct LnvClipboardImage {
    uint32_t width;             /* 1..16384 */
    uint32_t height;            /* 1..16384; total bytes <= LNV_CLIPBOARD_MAX_BYTES */
    uint8_t *rgba8;             /* straight-alpha RGBA8; free via lnv_platform_clipboard_free */
} LnvClipboardImage;
```

Decoded clipboard RGBA8 image (RFC-0026 §3.3).
@stability experimental

#### `lnv_platform_clipboard_set_image_rgba8`

```c
LNV_API LnvResult lnv_platform_clipboard_set_image_rgba8(LnvPlatform *platform,
                                                         uint32_t width, uint32_t height,
                                                         const uint8_t *rgba8);
```

Encode straight-alpha RGBA8 pixels as BMP (`image/bmp`) and place onto the clipboard (RFC-0026 §3.2-3.3).
Writes a 14-byte BITMAPFILEHEADER + 124-byte BITMAPV5HEADER (`BI_BITFIELDS`, 32bpp BGRA masks,
bottom-up `biHeight > 0`, 4-byte aligned stride) and submits via `lnv_platform_clipboard_set_data`.
@thread platform-thread
@ownership Borrows `platform` and `rgba8`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or zero dimension),
        LNV_ERR_LIMIT_EXCEEDED (dimension > 16384 or BMP payload > 64 MiB), LNV_ERR_OVERFLOW,
        LNV_ERR_BUSY (OS clipboard locked), LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_PRECONDITION (inside LnvDataOffer.provide, or Wayland without focus/valid input serial),
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO (on LNV_ERR_IO after acquiring
        the clipboard may have been cleared).
@stability experimental

#### `lnv_platform_clipboard_get_image_rgba8`

```c
LNV_API LnvResult lnv_platform_clipboard_get_image_rgba8(LnvPlatform *platform,
                                                         LnvClipboardImage *out_image);
```

Read `image/bmp` from the clipboard and decode to straight-alpha RGBA8 (RFC-0026 §3.2-3.3).
Supports 14-byte BITMAPFILEHEADER + BITMAPINFOHEADER(40B) / BITMAPV4HEADER(108B) / BITMAPV5HEADER(124B),
uncompressed `BI_RGB` (24/32bpp) and `BI_BITFIELDS` (32bpp), bottom-up and top-down rows.
When `image/bmp` is absent but another image MIME (e.g. `image/png`) is offered, returns `LNV_ERR_UNSUPPORTED`
(otherwise `LNV_ERR_NOT_FOUND`).
@thread platform-thread
@ownership Borrows `platform`. On LNV_OK, caller owns `out_image->rgba8` and MUST release it via
           `lnv_platform_clipboard_free(platform, out_image->rgba8)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_DATA,
        LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW, LNV_ERR_BUSY, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO.
        On error zeroes `*out_image` (when non-NULL).
@stability experimental

### Outgoing OS Drag-and-Drop (RFC-0026 §4, @stability experimental)

```c
#define LNV_DRAG_MAX_FILES       4096u
```

@stability experimental

```c
#define LNV_DRAG_MAX_PATH_BYTES  4096u
```

@stability experimental

```c
#define LNV_DRAG_MAX_MIME_ITEMS  32u
```

@stability experimental

```c
#define LNV_DRAG_MAX_TOTAL_BYTES (64u * 1024u * 1024u)
```

@stability experimental

```c
#define LNV_DRAG_MAX_PREVIEW_DIM 256u
```

@stability experimental

#### `LnvDragDesc`

```c
struct LnvDragDesc {
    uint32_t size;                        /* = sizeof(LnvDragDesc) */
    LnvDragAction allowed_actions;        /* default LNV_DRAG_ACTION_COPY; non-zero mask */
    const char *text_utf8;                /* default NULL; optional UTF-8 text */
    const char *const *file_paths_utf8;   /* default NULL; optional absolute UTF-8 file paths */
    uint32_t file_count;                  /* default 0; <= LNV_DRAG_MAX_FILES */
    const LnvClipboardItem *mime_items;   /* default NULL; optional custom MIME payloads */
    uint32_t mime_count;                  /* default 0; <= LNV_DRAG_MAX_MIME_ITEMS */
    const LnvPlatformIcon *preview_icon;  /* default NULL; optional drag preview (<= 256x256) */
    int32_t preview_hotspot_x_dip;        /* default 0 */
    int32_t preview_hotspot_y_dip;        /* default 0 */
    /* Supported on Windows, macOS, and Linux (X11/Wayland); elsewhere a drag with one of these is LNV_ERR_NOT_IMPLEMENTED. */
    const LnvDataOffer *offer;            /* default NULL; more types, whose content is made when a program asks for it */
    void *session;                        /* default NULL; comes back in LnvDropInput.session when the drag is over a window
                                           * of this platform */
};
```

Outgoing OS drag-and-drop descriptor (RFC-0026 §4.3, RFC-0040 §6.2).
Everything but `offer->user` and `session` is deep-copied before `lnv_platform_start_drag` returns.
@stability experimental

#### `lnv_drag_desc_default`

```c
LNV_INLINE LnvDragDesc lnv_drag_desc_default(void)
;
```

Return default-initialized LnvDragDesc (`size = sizeof(LnvDragDesc)`, `allowed_actions = COPY`).
@stability experimental

#### `lnv_platform_start_drag`

```c
LNV_API LnvResult lnv_platform_start_drag(LnvPlatform *platform, LnvPlatformWindow *source_window,
                                          const LnvDragDesc *desc, uint64_t *out_drag_id);
```

Start an external OS drag-and-drop session (RFC-0026 §4.2-4.3, RFC-0040 §6.2).
On Windows runs a synchronous OLE DoDragDrop modal loop (requires COM STA; MTA returns
LNV_ERR_PRECONDITION). Completes with a platform-level LNV_EVENT_DRAG_OUT_COMPLETE (window_id == 0).

On Windows it returns when the drag has ended; the LnvDropFn of this platform and `offer->provide` run inside it. So do not call it
in an event handler of an LnvUi: its controls cannot take the drag then, because the UI is busy, and the cursor says so. Call it
when the handler has returned, or use lnv_ui_start_drag, which does that by itself.

On macOS a drag without `offer` and `session` goes on after the function has returned. With one of them it is as on Windows: the function
returns when the drag has ended, and what is said here about the time in between holds there, too.

On Linux (X11 and Wayland) the drag is always asynchronous: the function returns once the drag begins, own windows keep rendering frames,
and `offer->provide`, `offer->make_files`, and `offer->release` run on the platform thread while events are pumped, ending with
LNV_EVENT_DRAG_OUT_COMPLETE. On Wayland `LnvDragOutEventData.x` and `y` are NaN.

There can only be one drag at a time on a desktop. While another program drags something, Windows refuses at once: this returns
LNV_ERR_BUSY then, there is no LNV_EVENT_DRAG_OUT_COMPLETE, and the pointer still belongs to the window.

`offer`: the content of a type is made when a program asks for the first time, which can be before the button is released, and is
kept until the drag is over. While `offer->provide` or `offer->make_files` runs, the functions of the clipboard and this one return
LNV_ERR_PRECONDITION. If `provide` fails, or makes more than LNV_TRANSFER_MAX_BYTES, nobody gets that type; only after
LNV_ERR_OUT_OF_MEMORY it is called again. If `make_files` fails, nothing was dropped, and LnvDragOutEventData.result says why. What
the other fields have for a type comes first. `offer->release` runs when nobody can ask any more, before LNV_EVENT_DRAG_OUT_COMPLETE.
On macOS there is an empty file in the place of each that `make_files` shall make, from the beginning of the drag on, because the Finder
and others do not take the name of a file that is not there. They are gone before `make_files` is called, and when the drag ends without
it, except those that have something in them by then. Their folder has to be there already. `make_files` runs whenever the button is
released outside of the windows of this platform: the system does not tell whether anybody takes them.

LnvDragOutEventData.remove_source is true on Windows if the source has to delete the original. With files (`file_paths_utf8`, or
"text/uri-list" in `mime_items` or `offer`) the other program has to say so in both ways which Windows has for that: what DoDragDrop
returns, and "Performed DropEffect". One that has moved them by itself, as Explorer does, reports only LNV_DRAG_ACTION_MOVE. Without
files the first way is enough if the program does not use the second one at all and has read something of the content after the
button was released: WordPad and others move text like that. On macOS it is true if the other program has taken the content to move it;
with files it is never true, because whoever moves files there moves them by itself. On Linux `remove_source` is true when an external
target finishes with LNV_DRAG_ACTION_MOVE and no files (`file_paths_utf8` or "text/uri-list") were offered. After a drag that nobody has
taken, LnvDragOutEventData.dropped tells on Windows, macOS, and Linux whether the button was released or the drag was cancelled; on
Wayland some compositors send only `cancelled` without `dnd_drop_performed` when released outside any surface, which cannot be
distinguished from Esc and reports `dropped = false`.
@thread platform-thread
@ownership Borrows `platform`, `source_window`, and `desc` (all payloads copied before return). Takes over `desc->offer` on
           LNV_OK, else leaves it to the caller. Borrows `desc->session` until LNV_EVENT_DRAG_OUT_COMPLETE.
           Writes optional non-zero `*out_drag_id` (0 on error when non-NULL), before the drag begins.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OVERFLOW, LNV_ERR_PRECONDITION, LNV_ERR_BUSY, LNV_ERR_UNSUPPORTED,
        (on Windows also with `offer` or `session` for a finger or a pen: the system follows the mouse),
        LNV_ERR_NOT_IMPLEMENTED (`offer` or `session` on a platform without external drag support, or with the host backend),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_cancel_drag`

```c
LNV_API LnvResult lnv_platform_cancel_drag(LnvPlatform *platform, uint64_t drag_id);
```

Request best-effort cancellation of an active outgoing drag session (RFC-0026 §4.3).
@thread platform-thread
@ownership Borrows `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or drag_id == 0), LNV_ERR_NOT_FOUND,
        LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_set_drop_handler`

```c
LNV_API LnvResult lnv_platform_set_drop_handler(LnvPlatform *platform, LnvDropFn fn, void *user);
```

Receive the drags of other programs on all windows, with their types and actions and the possibility to refuse (RFC-0040 §6). `fn`
answers during the call, because the system wants to know at once what the cursor shall look like. This replaces LNV_EVENT_DROP_*:
they are not produced while there is a handler. `fn` NULL ends it, and calling it again only changes `fn` and `user`.

`fn` runs inside lnv_platform_poll_event and _wait_event, and on Windows and macOS also inside lnv_platform_start_drag. A wait ends after it.
It gets LNV_DROP_PHASE_OVER for every movement, then either LEAVE, or once more OVER and DROP with the content of the type that it has
asked for. It must not take events, start a drag or destroy the platform; closing a window takes effect afterwards, and there is no
LEAVE for a window that is closed. An answer that `allowed` does not contain counts as LNV_DRAG_ACTION_NONE,
with one exception for drags of this platform, see below.
With lnv_app_enable_drag_drop, App has set its own function. Do not replace it: a drag that is over a window then never leaves it for
the control that it comes from, and LnvDataOffer.make_files is not called when the files are dropped into another program.

On Windows and macOS the content is fetched while the program that has it waits: if it is slow, this thread waits, too. On Linux X11
and Wayland it is fetched asynchronously (XdndSelection/INCR on X11, non-blocking wl_data_offer pipe on Wayland) without blocking
the event loop. If you answer LNV_DRAG_ACTION_MOVE for files of another program on Windows, you move them yourself, now or later:
that program is told not to delete them. On macOS and Linux there is no way to tell it, and `allowed` does not have
LNV_DRAG_ACTION_MOVE for files of another program, so that it does not delete them before they have been copied.
A drag that this platform has started with LnvDragDesc.session comes with that session and without content. `fn` knows itself what its
own drag allows: it may answer LNV_DRAG_ACTION_MOVE there also if `allowed` does not contain that. LNV_EVENT_DRAG_OUT_COMPLETE has one of
`allowed` then, `remove_source` is false there, and `fn` has to say itself that it has moved it. The cursor has no sign for copying.
@thread platform-thread
@return LNV_OK, LNV_ERR_UNSUPPORTED (mobile systems, the host backend, or headless Wayland without wl_seat /
        wl_data_device_manager: nothing is written to the log, the events come as before), LNV_ERR_PRECONDITION (inside `fn`),
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD. After an error everything is as before.
@ownership Borrows `user` until `fn` is NULL or the platform is destroyed.
@stability experimental

### File dialogs

#### `LnvFileDialogKind`

```c
typedef uint32_t LnvFileDialogKind;
```

```c
#define LNV_FILE_DIALOG_OPEN 0u
#define LNV_FILE_DIALOG_SAVE 1u
#define LNV_FILE_DIALOG_FOLDER 2u
```

#### `LnvFileDialogFilter`

```c
typedef struct LnvFileDialogFilter {
    const char *name;                 /* "Images" */
    const char *pattern;              /* "png;jpg" (extensions separated by ';'), or "*" */
} LnvFileDialogFilter;
```

#### `LnvFileDialogDesc`

```c
typedef struct LnvFileDialogDesc {
    uint32_t size;                    /* = sizeof(LnvFileDialogDesc) */
    LnvFileDialogKind kind;
    LnvPlatformWindow *parent;        /* optional */
    const LnvFileDialogFilter *filters;
    uint32_t filter_count;
    const char *default_location;     /* optional path */
    bool allow_many;                  /* OPEN and FOLDER */
    uint64_t request_id;              /* echoed in the LNV_EVENT_FILE_DIALOG event */
} LnvFileDialogDesc;
```

#### `lnv_file_dialog_desc_default`

```c
LNV_INLINE LnvFileDialogDesc lnv_file_dialog_desc_default(void)
;
```

#### `lnv_platform_show_file_dialog`

```c
LNV_API LnvResult lnv_platform_show_file_dialog(LnvPlatform *platform, const LnvFileDialogDesc *desc);
```

Show a system file dialog without blocking. The result arrives as an LNV_EVENT_FILE_DIALOG
event with `request_id`. All strings are copied.
iOS: one at a time, no LNV_FILE_DIALOG_FOLDER, and of `default_location` only the name counts, for SAVE. The user has made an empty file
when SAVE ends; open it with lnv_platform_file_open_uri and write.
@thread platform thread
@ownership Borrows `platform` and `desc` (strings copied).
@return LNV_OK (the dialog was requested), LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_BUSY (iOS: there is one already), LNV_ERR_IO.

### Files that the user has chosen (RFC-0025 §7, @stability experimental)

#### `LnvPlatformFile`

```c
typedef struct LnvPlatformFile LnvPlatformFile;
```

An open file; opaque. @stability experimental

```c
#define LNV_PLATFORM_FILE_READ     0x1u
#define LNV_PLATFORM_FILE_WRITE    0x2u
#define LNV_PLATFORM_FILE_TRUNCATE 0x4u      /* with WRITE: it is empty at first, and made if it is not there */
```

#### `LnvSeekOrigin`

```c
typedef uint32_t LnvSeekOrigin;
```

```c
#define LNV_SEEK_SET 0u
#define LNV_SEEK_CUR 1u
#define LNV_SEEK_END 2u
```

```c
#define LNV_PLATFORM_MAX_URI_BYTES 8192u
```

#### `lnv_platform_file_open_uri`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_file_open_uri(LnvPlatform *platform, const char *uri_utf8, uint32_t open_flags, LnvPlatformFile **out_file);
```

Open what LNV_EVENT_FILE_DIALOG has given, on every system: a path on the desktop, a URI on iOS and Android. Also what
lnv_platform_file_persist_uri has made of it. To save over a file, use LNV_PLATFORM_FILE_WRITE | LNV_PLATFORM_FILE_TRUNCATE; without
TRUNCATE the rest of a longer file stays.

iOS: only what the user has chosen can be opened. What is written becomes the file when it is closed, all at once, so a save that
fails leaves the old file as it was. A file that is still in the cloud is fetched first: on another thread this waits for it;
on the thread of the platform it begins, and LNV_ERR_BUSY says to try again.

Android: a content: URI is opened by the program that has the file, which may fetch it from the network. The thread of the platform
waits for that at most a second (for writing 9 s if the file is there); then LNV_ERR_BUSY says to try again, and the same call gets it as soon as
it is there. Another thread waits for it. What is written is in the file at once, so a save that fails leaves it half written.
@thread any-thread; one file is for one thread at a time
@ownership Borrows `platform` and `uri_utf8`. The caller closes `*out_file` with lnv_platform_file_close, best before
           lnv_platform_destroy, and at the latest before lnv_context_destroy.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED (also for a folder), LNV_ERR_BUSY,
        LNV_ERR_LIMIT_EXCEEDED (`uri_utf8` is longer than LNV_PLATFORM_MAX_URI_BYTES), LNV_ERR_UNSUPPORTED (Android: the program
        has no org.lunivect.platform.LnvSystem), LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_platform_file_display_name`

```c
LNV_API LnvResult lnv_platform_file_display_name(LnvPlatform *platform, const char *uri_utf8, LnvStrBuf *out_name);
```

The name of such a file for people, for a title bar or a list of recent files. On the desktop that is the last part of the path, whether
the file is there or not.
@thread any-thread
@ownership Borrows `platform` and `uri_utf8`; appends to `out_name`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
        LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_platform_file_persist_uri`

```c
LNV_API LnvResult lnv_platform_file_persist_uri(LnvPlatform *platform, const char *uri_utf8, uint32_t open_flags, LnvStrBuf *out_token);
```

Text to store that opens the same file when the program runs the next time: on iOS a bookmark that also follows a file that is moved or
renamed, on the desktop the full path. Everything here that takes a URI takes it.
@thread any-thread
@ownership Borrows `platform` and `uri_utf8`; appends up to LNV_PLATFORM_MAX_URI_BYTES bytes to `out_token`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED,
        LNV_ERR_IO, or LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_platform_file_read`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_file_read(LnvPlatformFile *file, void *buf, size_t size, size_t *out_read);
```

Read up to `size` bytes. `*out_read == 0` with LNV_OK: the end.
@thread one thread per file at a time
@ownership Borrows `file` and `buf`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not opened for it), or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_file_write`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_file_write(LnvPlatformFile *file, const void *buf, size_t size, size_t *out_written);
```

Write `size` bytes. `out_written` (may be NULL) is less only after an error.
@thread one thread per file at a time
@ownership Borrows `file` and `buf`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (not opened for it), LNV_ERR_NO_SPACE, or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_file_seek`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_file_seek(LnvPlatformFile *file, int64_t offset, LnvSeekOrigin origin, uint64_t *out_pos);
```

Where the next read or write is. `out_pos` (may be NULL) gets it from the beginning of the file.
@thread one thread per file at a time
@ownership Borrows `file`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: before the beginning), LNV_ERR_UNSUPPORTED (a pipe or the like), or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_file_size`

```c
LNV_API LnvResult lnv_platform_file_size(LnvPlatformFile *file, uint64_t *out_size);
```

How large it is, with what has been written.
@thread one thread per file at a time
@ownership Borrows `file`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (a pipe or the like), or LNV_ERR_IO.
@stability experimental

#### `lnv_platform_file_close`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_file_close(LnvPlatformFile *file);
```

Close it. After writing, what this returns says whether the file is on the disk; on iOS it is only now put where the user has chosen, and
after a write that failed it is not; it can wait there until other programs let go of the file, so close a large one on another thread.
NULL is nothing to do.
@thread one thread per file at a time
@ownership Consumes `file`, also after an error.
@return LNV_OK, LNV_ERR_ACCESS_DENIED, LNV_ERR_NO_SPACE, or LNV_ERR_IO.
@stability experimental

### System Tray (RFC-0026 §5, @stability experimental)

#### `LnvPlatformTray`

```c
typedef struct LnvPlatformTray LnvPlatformTray;
```

Opaque system tray icon handle. @stability experimental

#### `LnvTrayItemKind`

```c
typedef uint32_t LnvTrayItemKind;
```

System tray menu item kind. @stability experimental

```c
#define LNV_TRAY_ITEM_BUTTON    0u
#define LNV_TRAY_ITEM_CHECKBOX  1u
#define LNV_TRAY_ITEM_SUBMENU   2u
#define LNV_TRAY_ITEM_SEPARATOR 3u
```

```c
#define LNV_TRAY_MAX_DEPTH         8u
```

@stability experimental

```c
#define LNV_TRAY_MAX_ITEMS         256u
```

@stability experimental

```c
#define LNV_TRAY_MAX_LABEL_BYTES   256u
```

@stability experimental

```c
#define LNV_TRAY_MAX_TOOLTIP_BYTES 256u
```

@stability experimental

```c
#define LNV_TRAY_MAX_ICON_DIM      256u
```

@stability experimental

#### `LnvTrayMenuItem`

```c
typedef struct LnvTrayMenuItem {
    uint32_t item_id;           /* non-zero and globally unique across the tree (ignored for SEPARATOR) */
    LnvTrayItemKind kind;
    const char *label_utf8;     /* NULL for SEPARATOR; valid non-empty UTF-8 <= 256 B otherwise */
    bool enabled;
    bool checked;               /* CHECKBOX only */
    const struct LnvTrayMenuItem *submenu_items;
    uint32_t submenu_count;
} LnvTrayMenuItem;
```

Single tray menu entry (array element struct without `size`; RFC-0021 §3 / RFC-0026 §5).
@stability experimental

#### `LnvTrayDesc`

```c
typedef struct LnvTrayDesc {
    uint32_t size;              /* = sizeof(LnvTrayDesc) */
    const LnvPlatformIcon *icon;/* default NULL; optional (1..256 RGBA8) */
    const char *tooltip_utf8;   /* default NULL; optional UTF-8 <= 256 B */
} LnvTrayDesc;
```

System tray creation descriptor (RFC-0026 §5).
@stability experimental

#### `lnv_tray_desc_default`

```c
LNV_INLINE LnvTrayDesc lnv_tray_desc_default(void)
;
```

Return default-initialized LnvTrayDesc (`size = sizeof(LnvTrayDesc)`, icon/tooltip NULL).
@stability experimental

#### `lnv_platform_tray_create`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_platform_tray_create(LnvPlatform *platform, const LnvTrayDesc *desc,
                                                          LnvPlatformTray **out_tray);
```

Create a system tray icon (wraps SDL3 SDL_CreateTray; RFC-0026 §5).
@thread platform-thread
@ownership Caller owns `*out_tray` (NULL on error); destroy with lnv_platform_tray_destroy before `platform`.
           `desc`, `icon`, and `tooltip_utf8` are deep-copied before return.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
        LNV_ERR_UNSUPPORTED, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_tray_destroy`

```c
LNV_API void lnv_platform_tray_destroy(LnvPlatformTray *tray);
```

Destroy a tray icon and drop queued LNV_EVENT_TRAY_ACTIVATED events for its tray_id. Accepts NULL.
@thread platform-thread
@ownership Consumes `tray`.
@return None.
@stability experimental

#### `lnv_platform_tray_id`

```c
LNV_API uint32_t lnv_platform_tray_id(const LnvPlatformTray *tray);
```

Return the non-zero unique ID of `tray` (matches LnvTrayEventData::tray_id).
@thread platform-thread
@ownership Borrows `tray`.
@return Non-zero tray_id, or `0u` on NULL or wrong thread.
@stability experimental

#### `lnv_platform_tray_set_icon`

```c
LNV_API LnvResult lnv_platform_tray_set_icon(LnvPlatformTray *tray, const LnvPlatformIcon *icon);
```

Update or clear (`icon == NULL`) the tray icon. Preserves previous icon on error.
@thread platform-thread
@ownership Borrows `tray` and `icon` (deep-copied before return).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_tray_set_tooltip`

```c
LNV_API LnvResult lnv_platform_tray_set_tooltip(LnvPlatformTray *tray, const char *tooltip_utf8);
```

Update or clear (`tooltip_utf8 == NULL`) the tray tooltip. Preserves previous tooltip on error.
@thread platform-thread
@ownership Borrows `tray` and `tooltip_utf8` (deep-copied before return).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_platform_tray_set_menu`

```c
LNV_API LnvResult lnv_platform_tray_set_menu(LnvPlatformTray *tray,
                                             const LnvTrayMenuItem *items, uint32_t count);
```

Atomically replace (`items != NULL`) or clear (`items == NULL && count == 0`) the tray menu.
Validates entire tree (depth <= 8, items <= 256, unique item_id, valid UTF-8 <= 256B) before mutating;
previous menu remains intact on any failure.
@thread platform-thread
@ownership Borrows `tray` and `items` (deep-copied before return).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED, LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

### Native Global Application Menu Bar (RFC-0026 §7, @stability experimental)

#### `LnvAppMenuItemKind`

```c
typedef uint32_t LnvAppMenuItemKind;
```

Application menu item kind. @stability experimental

```c
#define LNV_APP_MENU_ITEM_ACTION    0u
#define LNV_APP_MENU_ITEM_CHECKBOX  1u
#define LNV_APP_MENU_ITEM_SUBMENU   2u
#define LNV_APP_MENU_ITEM_SEPARATOR 3u
```

```c
#define LNV_APP_MENU_MAX_TOP_MENUS   32u
```

@stability experimental

```c
#define LNV_APP_MENU_MAX_DEPTH       8u
```

@stability experimental

```c
#define LNV_APP_MENU_MAX_ITEMS       512u
```

@stability experimental

```c
#define LNV_APP_MENU_MAX_LABEL_BYTES 256u
```

@stability experimental

#### `LnvAppMenuShortcut`

```c
typedef struct LnvAppMenuShortcut {
    LnvKey key;                 /* LNV_KEY_UNKNOWN (0u) = no shortcut */
    LnvKeyMods mods;            /* non-function keys require SUPER/CTRL/ALT (IME safety) */
} LnvAppMenuShortcut;
```

Keyboard shortcut for a global application menu item (RFC-0026 §7.3). @stability experimental

#### `LnvAppMenuItem`

```c
struct LnvAppMenuItem {
    uint32_t item_id;           /* non-zero and globally unique (0 allowed for SEPARATOR/SUBMENU/OS roles) */
    LnvAppMenuItemKind kind;
    LnvAppMenuRole role;        /* default LNV_APP_MENU_ROLE_NONE (0u) */
    const char *label_utf8;     /* NULL for SEPARATOR; valid non-empty UTF-8 <= 256 B otherwise */
    LnvAppMenuShortcut shortcut;/* { LNV_KEY_UNKNOWN, 0u } = no shortcut */
    bool enabled;
    bool checked;               /* CHECKBOX only */
    const struct LnvAppMenuItem *submenu_items;
    uint32_t submenu_count;
};
```

Single global application menu entry (array element without `size`; RFC-0026 §7.3). @stability experimental

#### `lnv_platform_set_app_menu`

```c
LNV_API LnvResult lnv_platform_set_app_menu(LnvPlatform *platform,
                                            const LnvAppMenuItem *top_menus, uint32_t count,
                                            uint64_t *out_menu_epoch);
```

Atomically replace (`top_menus != NULL`) or reset to default (`top_menus == NULL && count == 0`)
the application-global native menu bar (macOS NSMenu / host callback; RFC-0026 §7.2-7.3).
Validates entire tree (limits, UTF-8, unique item_id, unique shortcut, IME-safe modifiers) before
mutating; previous menu and menu_epoch remain intact on any failure.
@thread platform-thread
@ownership Borrows `platform` and `top_menus` (deep-copied before return); writes optional `*out_menu_epoch`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
        LNV_ERR_PRECONDITION, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_UNSUPPORTED (non-macOS / host without hook),
        LNV_ERR_IO, or LNV_ERR_WRONG_THREAD. On error `*out_menu_epoch` is untouched.
@stability experimental

#### `lnv_platform_app_menu_epoch`

```c
LNV_API uint64_t lnv_platform_app_menu_epoch(const LnvPlatform *platform);
```

Return the current monotonic app-menu epoch (incremented on every successful `set_app_menu`).
@thread platform-thread
@ownership Borrows `platform`.
@return Current epoch (>= 1 after first set_app_menu), or `0u` on NULL, wrong thread, or unsupported.
@stability experimental

#### `lnv_platform_app_menu_set_item_state`

```c
LNV_API LnvResult lnv_platform_app_menu_set_item_state(LnvPlatform *platform, uint32_t item_id,
                                                       bool enabled, bool checked);
```

Incrementally update enabled/checked state of a single item without rebuilding the menu tree or
advancing `menu_epoch`. Deferred cleanly if currently inside OS menu tracking (RFC-0026 §7.2).
@thread platform-thread
@ownership Borrows `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or item_id == 0), LNV_ERR_NOT_FOUND,
        LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@stability experimental

### Displays and theme

#### `LnvDisplayInfo`

```c
typedef struct LnvDisplayInfo {
    uint32_t id;
    char name[64];
    LnvRect bounds;                   /* DIP, in the desktop coordinate space */
    LnvRect usable_bounds;            /* without task bars and docks */
    float content_scale;              /* pixels per DIP */
    float refresh_rate;               /* Hz; 0 = unknown */
} LnvDisplayInfo;
```

#### `lnv_platform_display_count`

```c
LNV_API uint32_t lnv_platform_display_count(LnvPlatform *platform);
```

Return the number of connected displays. @thread platform thread @ownership Borrows `platform`. @return Display count (0 if none or unsupported).

#### `lnv_platform_display_info`

```c
LNV_API LnvResult lnv_platform_display_info(LnvPlatform *platform, uint32_t index, LnvDisplayInfo *out_info);
```

Query info for display `index`. @thread platform thread @ownership Borrows `platform`; writes caller-owned `*out_info`. @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (index out of range), LNV_ERR_UNSUPPORTED.

#### `LnvDisplayInfoEx`

```c
typedef struct LnvDisplayInfoEx {
    uint32_t size;                    /* = sizeof(LnvDisplayInfoEx) */
    uint32_t id;
    char name[64];
    int32_t desktop_x, desktop_y;     /* virtual desktop origin (may be negative; adjacent displays do not overlap) */
    int32_t desktop_w, desktop_h;     /* virtual desktop extent in the same coordinate space */
    int32_t usable_x, usable_y;       /* usable work-area origin excluding taskbar / dock */
    int32_t usable_w, usable_h;
    int32_t pixel_w, pixel_h;         /* physical resolution in pixels */
    float content_scale;              /* pixels per DIP (1.0, 1.25, 1.5, 2.0, ...) */
    float coord_scale;                /* desktop coord units per DIP (Win/X11 = content_scale; macOS = 1.0) */
    float refresh_rate;               /* Hz; 0 = unknown */
    bool primary;                     /* true for the primary display */
} LnvDisplayInfoEx;
```

Extended display geometry and mixed-DPI scaling metadata (RFC-0026 §2.2).
Preserves non-overlapping virtual desktop topology across heterogeneous DPI monitors.
@stability experimental

#### `lnv_display_info_ex_default`

```c
LNV_INLINE LnvDisplayInfoEx lnv_display_info_ex_default(void)
;
```

Return default-initialized LnvDisplayInfoEx (`content_scale = 1.0f`, `coord_scale = 1.0f`; RFC-0026 §2.2).
@stability experimental

#### `lnv_platform_display_info_ex`

```c
LNV_API LnvResult lnv_platform_display_info_ex(LnvPlatform *platform, uint32_t index,
                                               LnvDisplayInfoEx *out_info);
```

Query extended display geometry and mixed-DPI scaling metadata (RFC-0026 §2.2).
@thread platform-thread
@ownership Borrows `platform`; writes `*out_info` within `out_info->size`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, size < sizeof(uint32_t), or index >= display_count),
        LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, or LNV_ERR_IO. On error `*out_info` is untouched.
@stability experimental

#### `lnv_platform_system_theme`

```c
LNV_API LnvSystemTheme lnv_platform_system_theme(LnvPlatform *platform);
```

Return the OS preferred light/dark theme hint. @thread platform thread @ownership Borrows `platform`. @return `LnvSystemTheme` value (`LNV_THEME_UNKNOWN` if unsupported).

#### `lnv_platform_system_prefs`

```c
LNV_API LnvResult lnv_platform_system_prefs(LnvPlatform *platform, LnvSystemPrefs *out_prefs);
```

Query system accessibility & appearance preferences snapshot (RFC-0026 §6.1).
@thread platform-thread
@ownership Borrows `platform`; writes `*out_prefs` within `out_prefs->size`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL or size < sizeof(uint32_t)),
        LNV_ERR_PRECONDITION (re-entrant call from host callback),
        LNV_ERR_WRONG_THREAD, or LNV_ERR_UNSUPPORTED. On error `*out_prefs` is untouched.
@stability experimental

#### `lnv_platform_preferred_locales`

```c
LNV_API LnvResult lnv_platform_preferred_locales(LnvPlatform *platform,
                                                 LnvStrBuf *out_nul_separated,
                                                 uint32_t *out_count);
```

Append user-preferred normalized BCP-47 locale tags (NUL-separated, e.g. "zh-CN\0en-US\0")
to `out_nul_separated` (capped at 64 tags / 4 KiB; RFC-0026 §6.1).
@thread platform-thread
@ownership Borrows `platform`; appends to `out_nul_separated` and writes optional `*out_count`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY,
        LNV_ERR_WRONG_THREAD, LNV_ERR_IO, or LNV_ERR_UNSUPPORTED.
        On error `out_nul_separated` is rolled back to its original length and `*out_count` = 0.
@stability experimental

#### `lnv_platform_date_style`

```c
LNV_API LnvResult lnv_platform_date_style(LnvPlatform *platform, const char *language, LnvDateStyle *out_style,
                                          LnvStrBuf *out_text);
```

How the system writes dates in a language, always in the Gregorian calendar.
@param language BCP 47 ("de", "zh-CN"), or NULL for the regional settings of the user, which may be of another language
       than the one that the desktop is in.
@param out_style `size` set by the caller. Its strings are in `out_text` and live until that changes or is destroyed.
@param out_text Initialised by the caller; its content is replaced.
@return LNV_OK; LNV_ERR_NOT_FOUND (the system does not know the language) and LNV_ERR_UNSUPPORTED (the backend cannot
        ask), both with what lnv_date_style_default() has in `*out_style`; LNV_ERR_INVALID_ARGUMENT,
        LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, which leave the outputs as they were.
@ownership Borrows `platform` and `language`; writes to the outputs of the caller.
@thread platform-thread
@stability experimental

#### `lnv_platform_default_text_direction`

```c
LNV_API LnvLocaleTextDirection lnv_platform_default_text_direction(LnvPlatform *platform);
```

Derive default writing direction from the platform's primary preferred locale (RFC-0026 §6.1).
@thread platform-thread
@ownership Borrows `platform`.
@return LNV_LOCALE_DIRECTION_RTL (2u) or LNV_LOCALE_DIRECTION_LTR (1u);
        returns LNV_LOCALE_DIRECTION_LTR (1u) on NULL, wrong thread, or unsupported/unavailable locale.
@stability experimental

#### `lnv_locale_text_direction`

```c
LNV_API LnvLocaleTextDirection lnv_locale_text_direction(const char *bcp47);
```

Pure helper: derive writing direction from a BCP-47 locale tag with script-subtag precedence
(RFC-0026 §6.1, updated 2026-12-21 with all 37 Unicode 16.0 R/AL scripts + Aran).
Performs zero heap allocations, never consults global locale, and stops at 256 bytes.
@thread any-thread
@ownership Borrows `bcp47`.
@return LNV_LOCALE_DIRECTION_RTL (2u) or LNV_LOCALE_DIRECTION_LTR (1u);
        returns LNV_LOCALE_DIRECTION_LTR (1u) on NULL, empty, malformed, oversized, or unknown tag.
@stability experimental

#### `lnv_platform_open_url`

```c
LNV_API LnvResult lnv_platform_open_url(LnvPlatform *platform, const char *url);
```

Open a URL (`http`, `https`, `mailto`) with the system's default handler (RFC-0011 §15.3).
Must be valid UTF-8, at most 8192 bytes, with no ASCII control characters; other schemes (including `file:`) are rejected.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED, LNV_ERR_IO.
@ownership Borrows `platform` and `url`.
@thread platform thread
@stability stable

### High-Precision Raw Input Channel (T4-PLAT-04, RFC-0018, @stability experimental)

#### `LnvRawInputDeviceMask`

```c
typedef uint32_t LnvRawInputDeviceMask;
```

```c
#define LNV_RAW_INPUT_KEYBOARD 0x1u /* Physical keyboard key make/break edges */
```

#### `LnvRawInputFlags`

```c
typedef uint32_t LnvRawInputFlags;
```

```c
#define LNV_RAW_INPUT_BACKGROUND 0x1u /* Opt-in: receive events while unfocused (Win32 RIDEV_INPUTSINK) */
```

#### `LnvRawInputTimestampSource`

```c
typedef uint32_t LnvRawInputTimestampSource;
```

```c
#define LNV_RAW_INPUT_TIME_NONE             0u /* Raw input channel unavailable */
#define LNV_RAW_INPUT_TIME_DEDICATED_THREAD 1u /* Independent high-priority OS input thread (Win32 Raw Input QPC) */
#define LNV_RAW_INPUT_TIME_PLATFORM_EVENT   2u /* Fallback: mirrored from platform backend key events */
#define LNV_RAW_INPUT_TIME_HOST_INJECTED    3u /* Host backend: caller-injected timestamps */
```

```c
#define LNV_RAW_INPUT_DEFAULT_CAPACITY 2048u
#define LNV_RAW_INPUT_MIN_CAPACITY     64u
#define LNV_RAW_INPUT_MAX_CAPACITY     16384u
```

```c
#define LNV_RAW_INPUT_EVENT_PRESSED    0x1u /* 1 = key down (make), 0 = key up (break) */
#define LNV_RAW_INPUT_EVENT_REPEAT     0x2u /* OS key auto-repeat while key already held */
#define LNV_RAW_INPUT_EVENT_BACKGROUND 0x4u /* Delivered while process was not foreground (RIDEV_INPUTSINK) */
```

#### `LnvPlatformRawInputCaps`

```c
typedef struct LnvPlatformRawInputCaps {
    uint32_t size;                           /* = sizeof(LnvPlatformRawInputCaps) */
    LnvRawInputDeviceMask supported_devices; /* Devices supported by this backend */
    LnvRawInputTimestampSource time_source;  /* Precision level when enabled */
    bool supports_background;                /* True if LNV_RAW_INPUT_BACKGROUND is supported */
    uint32_t max_capacity;                   /* Always <= LNV_RAW_INPUT_MAX_CAPACITY */
} LnvPlatformRawInputCaps;
```

#### `lnv_platform_raw_input_caps_default`

```c
LNV_INLINE LnvPlatformRawInputCaps lnv_platform_raw_input_caps_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvPlatformRawInputCaps with `size` set. @stability experimental

#### `LnvRawInputDesc`

```c
typedef struct LnvRawInputDesc {
    uint32_t size;                           /* = sizeof(LnvRawInputDesc) */
    LnvRawInputDeviceMask devices;           /* Required non-zero bitmask (Phase 4: LNV_RAW_INPUT_KEYBOARD) */
    LnvRawInputFlags flags;                  /* 0 = foreground-only (default); or LNV_RAW_INPUT_BACKGROUND */
    uint32_t capacity;                       /* 0 -> LNV_RAW_INPUT_DEFAULT_CAPACITY (2048); rounded up to pow2 in [64, 16384] */
} LnvRawInputDesc;
```

#### `lnv_raw_input_desc_default`

```c
LNV_INLINE LnvRawInputDesc lnv_raw_input_desc_default(void)
;
```

#### `LnvRawInputEvent`

```c
typedef struct LnvRawInputEvent {
    int64_t timestamp_ns;                    /* Monotonic non-decreasing in lnv_time_now_ns() domain */
    uint64_t device_id;                      /* Opaque OS device identifier (Win32 HANDLE cast to u64; 0 if unknown) */
    uint32_t scancode;                       /* USB HID usage / LNV_SCANCODE_* matching LnvKeyEventData::scancode */
    LnvRawInputDeviceMask device_kind;       /* LNV_RAW_INPUT_KEYBOARD */
    uint32_t flags;                          /* LNV_RAW_INPUT_EVENT_* */
    uint32_t sequence;                       /* Monotonic per-channel sequence number (wraps at UINT32_MAX) */
} LnvRawInputEvent;
```

#### `LnvRawInputStats`

```c
typedef struct LnvRawInputStats {
    uint32_t size;                           /* = sizeof(LnvRawInputStats) */
    uint64_t received_count;                 /* Total events captured by producer since enable */
    uint64_t dropped_count;                  /* Total events dropped on ring overflow since enable */
    uint32_t capacity;                       /* Actual ring capacity (0 when disabled) */
    uint32_t pending;                        /* Approximate unread events currently in ring */
    LnvRawInputTimestampSource time_source;  /* Active timestamp source (NONE when disabled) */
    bool active;                             /* True while enabled */
} LnvRawInputStats;
```

#### `lnv_raw_input_stats_default`

```c
LNV_INLINE LnvRawInputStats lnv_raw_input_stats_default(void)
;
```

@thread any-thread @ownership None. @return A zeroed LnvRawInputStats with `size` set. @stability experimental

#### `lnv_platform_raw_input_caps`

```c
LNV_API LnvResult lnv_platform_raw_input_caps(const LnvPlatform *platform,
                                              LnvPlatformRawInputCaps *out_caps);
```

Query high-precision raw input capabilities of `platform` (RFC-0018, RFC-0022 OQ-1 / KI-073).
Caller must set `out_caps->size = sizeof(LnvPlatformRawInputCaps)`. Writes at most
min(out_caps->size, sizeof(LnvPlatformRawInputCaps)) bytes, never touches bytes past that range,
and writes back the actual written byte count into `out_caps->size`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT (writes 0 bytes if `out_caps == NULL` or
        `out_caps->size < LNV_PLATFORM_RAW_INPUT_CAPS_SIZE_1_0`), or LNV_ERR_WRONG_THREAD.
@ownership Does not retain `out_caps`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_enable`

```c
LNV_API LnvResult lnv_platform_raw_input_enable(LnvPlatform *platform,
                                                const LnvRawInputDesc *desc);
```

Enable the high-precision raw input channel on `platform` (RFC-0018).
Allocates the fixed SPSC ring buffer once and (on Windows SDL3) spawns the dedicated input thread.
Calling when already enabled returns LNV_ERR_ALREADY_EXISTS (call disable first).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED (capacity > 16384),
        LNV_ERR_ALREADY_EXISTS, LNV_ERR_UNSUPPORTED, LNV_ERR_WRONG_THREAD,
        LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_IO (OS device registration or thread creation failed).
@ownership Does not retain `desc`. Channel is automatically disabled on lnv_platform_destroy.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_disable`

```c
LNV_API void lnv_platform_raw_input_disable(LnvPlatform *platform);
```

Disable the raw input channel, unregister OS raw devices, join the dedicated thread (if any),
and release the SPSC ring buffer (RFC-0018). Idempotent no-op when disabled or `platform == NULL`.
@return None.
@ownership Releases channel resources owned by `platform`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_drain`

```c
LNV_API LnvResult lnv_platform_raw_input_drain(LnvPlatform *platform,
                                               LnvRawInputEvent *out_events,
                                               uint32_t max_events,
                                               uint32_t *out_count,
                                               uint64_t *out_dropped_since_last);
```

Drain up to `max_events` pending raw input events into caller-owned `out_events` (RFC-0018).
Strictly zero heap allocations and wait-free SPSC consumer on the platform thread.
When `out_dropped_since_last != NULL`, atomically reads and resets the overflow drop counter
accumulated since the previous drain call.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not enabled), or LNV_ERR_WRONG_THREAD.
@ownership Writes into caller buffer `out_events`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_stats`

```c
LNV_API LnvResult lnv_platform_raw_input_stats(const LnvPlatform *platform,
                                               LnvRawInputStats *out_stats);
```

Query cumulative statistics of the raw input channel (RFC-0018).
Caller must set `out_stats->size = sizeof(LnvRawInputStats)`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
@ownership Does not retain `out_stats`.
@thread platform thread
@stability experimental

#### `lnv_platform_raw_input_inject`

```c
LNV_API LnvResult lnv_platform_raw_input_inject(LnvPlatform *platform,
                                                const LnvRawInputEvent *events,
                                                uint32_t count);
```

Inject synthetic raw input events into the host backend's raw input ring (RFC-0018).
On non-host backends, returns LNV_ERR_UNSUPPORTED.
If an injected event has `timestamp_ns == 0`, it is filled with `lnv_time_now_ns()`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (not enabled),
        LNV_ERR_UNSUPPORTED, or LNV_ERR_WRONG_THREAD.
@ownership Copies `events` into the ring.
@thread platform thread
@stability experimental

#### `lnv_platform_window_set_back_intercept`

```c
LNV_API LnvResult lnv_platform_window_set_back_intercept(LnvPlatformWindow *window, bool intercept);
```

Enable or disable intercepting system back navigation on `window` (Android, RFC-0025 §6).
When `intercept == true`, the OS suppresses its default back action and delivers
`LNV_EVENT_BACK_REQUESTED`. When `false`, Android 14+ performs the native
predictive-back-to-home animation directly.
@thread platform-thread
@ownership Borrows `window`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (desktop / iOS), or LNV_ERR_WRONG_THREAD.
@stability experimental

### Single-Instance Guard, Local IPC & Keep-Awake (RFC-0032, @stability experimental)

#### `LnvSingleInstance`

```c
typedef struct LnvSingleInstance LnvSingleInstance;
```

```c
#define LNV_SINGLE_INSTANCE_MAX_APP_ID_BYTES  128u
#define LNV_SINGLE_INSTANCE_MAX_ARGC          64u
#define LNV_SINGLE_INSTANCE_MAX_ARG_BYTES     4096u
#define LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES   256u
#define LNV_SINGLE_INSTANCE_MAX_MSG_BYTES     65536u
#define LNV_SINGLE_INSTANCE_MAX_PENDING       16u
```

#### `LnvSingleInstanceDesc`

```c
typedef struct LnvSingleInstanceDesc {
    uint32_t size;               /* = sizeof(LnvSingleInstanceDesc) */
    const char *app_id;          /* required: ASCII [A-Za-z0-9._-], 1..128 bytes */
    int argc;                    /* caller's main() argc (optional; 0 if none) */
    const char *const *argv;     /* UTF-8 argv (Windows callers pass GetCommandLineW-converted UTF-8) */
    const char *working_dir;     /* optional UTF-8 cwd for resolving relative file paths */
    uint32_t forward_timeout_ms; /* 0 = default (2000 ms), clamped to [100, 10000] */
} LnvSingleInstanceDesc;
```

Configuration for early two-phase single-instance acquisition (RFC-0032 §2.2).
@stability experimental

#### `lnv_single_instance_desc_default`

```c
LNV_INLINE LnvSingleInstanceDesc lnv_single_instance_desc_default(void)
;
```

Return default-initialized LnvSingleInstanceDesc. @stability experimental

#### `lnv_single_instance_acquire`

```c
LNV_MUST_CHECK LNV_API LnvResult lnv_single_instance_acquire(LnvContext *ctx,
                                                             const LnvSingleInstanceDesc *desc,
                                                             LnvSingleInstance **out_handle,
                                                             bool *out_is_primary);
```

Acquire per-user single-instance lock WITHOUT initializing LnvPlatform, SDL, or GPU (RFC-0032 §2.2).
Primary instances do NOT enforce IPC argv count/length limits (even argc > 64 succeeds).
Second instances skip `argv[0]`, skip any single argument > 4 KiB with a warning log,
read XDG_ACTIVATION_TOKEN (Wayland) / DESKTOP_STARTUP_ID (X11), split remaining arguments
into bounded IPC batches (<= 64 args, <= 64 KiB payload each) sent over internal local IPC,
set `*out_is_primary = false` with `*out_handle = NULL`, and return LNV_OK so main() can
exit within milliseconds. Forwarded entries in LNV_EVENT_OPEN_FILES are raw CLI arguments
after `argv[0]` (may contain flags/options; the app parses them).
Multi-batch forwards (2..64 chunks, up to 4096 arguments) use the v2 batched wire header
carrying `(batch_id, batch_index, batch_count)` so the primary reassembles each forwarding
invocation into ONE LNV_EVENT_OPEN_FILES event without interleaving concurrent secondaries
(KI-1101). Single-batch launches (<= 64 args) and mixed-version peers interoperate without
data loss: a v2 primary accepts incoming v1 frames directly, and a v2 secondary whose first
v2 chunk is rejected by an older v1 primary automatically falls back to v1 chunks for that
forward. Before attach_platform, the 16-event inbox drops excess complete events (after ACK)
with a warning log.
On Windows, if the primary runs elevated and a secondary runs unelevated, OpenProcessToken
denies SID inspection and acquire returns LNV_ERR_ACCESS_DENIED (fail-closed, KI-1100).
If a primary is exiting and releases its lock while a secondary retries forwarding, the
secondary re-attempts the lock and promotes to primary instead of timing out (if the primary
is alive and hung, LNV_ERR_TIMEOUT is still returned per RFC-0032 OQ-2).

@thread owner thread of `ctx` (may be called at the very start of main()).
@ownership Caller destroys `*out_handle` with lnv_single_instance_destroy.
           When the allocator is custom, it must be thread-safe (used by the listener thread).
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_TIMEOUT,
        LNV_ERR_ACCESS_DENIED, LNV_ERR_IO, LNV_ERR_WRONG_THREAD, LNV_ERR_UNSUPPORTED,
        LNV_ERR_OUT_OF_MEMORY.
@stability experimental

#### `lnv_single_instance_attach_platform`

```c
LNV_API LnvResult lnv_single_instance_attach_platform(LnvSingleInstance *inst,
                                                      LnvPlatform *platform);
```

Attach an LnvPlatform to begin dispatching LNV_EVENT_OPEN_FILES on the platform event loop (RFC-0032 §2.2).
Messages received before attachment are queued in a bounded FIFO (max 16 messages; excess
dropped with a warning log) and flushed after attachment.
Pass `platform = NULL` to detach before destroying the platform.
Attaching a new handle automatically detaches any handle previously attached to `platform`.

@thread owner thread
@ownership Borrows `inst` and `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD.
@stability experimental

#### `lnv_single_instance_destroy`

```c
LNV_API void lnv_single_instance_destroy(LnvSingleInstance *inst);
```

Release the single-instance lock and stop the internal IPC listener. Accepts NULL.
@thread owner thread (must detach from any attached platform first)
@ownership Consumes `inst`.
@return None.
@stability experimental

#### `lnv_platform_window_raise`

```c
LNV_API LnvResult lnv_platform_window_raise(LnvPlatform *platform,
                                            LnvPlatformWindow *window,
                                            const char *activation_token);
```

Raise/activate a window, honoring foreground-activation handoff when invoked from
LNV_EVENT_OPEN_FILES (RFC-0032 §2.2).
On Wayland, non-empty `activation_token` is submitted via `xdg_activation_v1.activate` (returns
LNV_ERR_UNSUPPORTED if the compositor does not advertise `xdg_activation_v1`; NULL falls back to
best-effort raise). On X11, non-empty `activation_token` sets `_NET_STARTUP_ID`, sends
`_NET_ACTIVE_WINDOW` (using the parsed `_TIME` timestamp if present), and broadcasts startup
notification removal. When `activation_token` matches `XDG_ACTIVATION_TOKEN` or
`DESKTOP_STARTUP_ID` in the process environment, the consumed variable is unset so child
processes do not inherit it.
@thread owner thread
@ownership Borrows `platform`, `window`, and nullable `activation_token`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_UNSUPPORTED (Wayland
        compositor lacks `xdg_activation_v1` for a non-empty token; Android and iOS: a program
        cannot come to the front by itself, and its window fills the screen when it is there;
        host backend), LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `LnvKeepAwake`

```c
typedef uint32_t LnvKeepAwake;
```

OS idle / display keep-awake assertion kind (RFC-0032 §2.3). @stability experimental

```c
#define LNV_KEEP_AWAKE_OFF     0u /* release any keep-awake assertion held by Lunivect (default) */
#define LNV_KEEP_AWAKE_DISPLAY 1u /* prevent screensaver/display sleep via SDL_DisableScreenSaver; on Linux desktop this does NOT guarantee preventing idle system sleep */
#define LNV_KEEP_AWAKE_SYSTEM  2u /* prevent idle system sleep; display may turn off */
```

#### `lnv_platform_set_keep_awake`

```c
LNV_API LnvResult lnv_platform_set_keep_awake(LnvPlatform *platform, LnvKeepAwake kind);
```

Request or release an OS idle/display keep-awake assertion for this platform instance (RFC-0032 §2.3).
Automatically released on lnv_platform_destroy.
@thread owner thread
@ownership Borrows `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_UNSUPPORTED (e.g., LNV_KEEP_AWAKE_SYSTEM on Linux without login1 inhibitor, on
        Android and iOS; host backend), LNV_ERR_IO, or LNV_ERR_WRONG_THREAD.
@stability experimental

#### `LnvAudioSessionCategory`

```c
typedef uint32_t LnvAudioSessionCategory;
```

What the sound of a program is to the system of a phone (RFC-0025 §8.5.2). @stability experimental

```c
#define LNV_AUDIO_SESSION_PLAYBACK 0u /* music, films: heard although the phone is switched to silent, and the others are silent meanwhile */
#define LNV_AUDIO_SESSION_AMBIENT  1u /* games, sounds of an interface: silent with the phone, and over the music of others */
#define LNV_AUDIO_SESSION_RECORD   2u /* plays and records: calls, voice notes */
```

#### `lnv_platform_set_audio_session`

```c
LNV_API LnvResult lnv_platform_set_audio_session(LnvPlatform *platform, LnvAudioSessionCategory category);
```

Say what the sound of the program is, once, before the first sound. iOS: without it the sound is silent with the phone, and silences
others. The sound also goes on in the background if it is PLAYBACK or RECORD and Info.plist has `audio` in UIBackgroundModes. Android:
without it it is PLAYBACK; the sound goes on in the background if the manifest has a service of the type `mediaPlayback`; AMBIENT does not
ask for the audio focus, and is stopped by nobody. Desktops have nothing like it: LNV_OK, and nothing happens. The device rests when
nothing has been heard for 3 s, but others whose music was silenced go on only when the last LnvAudioOutput is closed, or on Android when
their user says so.
@thread owner thread
@ownership Borrows `platform`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO (the system refuses), LNV_ERR_UNSUPPORTED (Android: the program has no
        org.lunivect.platform.LnvSystem), or LNV_ERR_WRONG_THREAD.
@stability experimental

## `lunivect/platform_android.h`

Lunivect Platform - Android GameActivity entry and activity binding (RFC-0025 §3.1.1, §10.1).
SPDX-License-Identifier: MIT

Intentionally avoids including <jni.h> or <game-activity/GameActivity.h> so public C/C++
consumers remain insulated from Android NDK / AGDK headers.
@stability experimental

#### `lnv_platform_android_attach_activity`

```c
LNV_API LnvResult lnv_platform_android_attach_activity(void *game_activity);
```

Bind `game_activity` (a `GameActivity *`) to the calling native thread so
`lnv_platform_create(..., LNV_PLATFORM_BACKEND_ANDROID, ...)` attaches to its lifecycle bridge.

Equivalent to `lnv_platform_android_attach_activity_ex(game_activity, NULL)`: no AGDK callback
table is supplied, so soft keyboard, window insets, and IME mirror sync are unavailable and
those calls return `LNV_ERR_UNSUPPORTED` (unless the bridge already received a table via
`lnv_platform_android_entry_start`). Custom hosts supplying their own `GameActivity_onCreate`
should prefer `lnv_platform_android_attach_activity_ex` with
`lnv_android_entry_default_agdk_ops()`. Passing NULL clears the current thread's binding.

@thread native-lunivect-thread
@ownership Borrows `game_activity` (caller guarantees lifetime exceeds `LnvPlatform`).
@return LNV_OK, or LNV_ERR_UNSUPPORTED on non-Android platforms.
@stability experimental

#### `LnvAndroidAgdkOps`

```c
typedef struct LnvAndroidAgdkOps {
    uint32_t size; /* = sizeof(LnvAndroidAgdkOps) */
    int32_t (*get_density_dpi)(void *activity);
    void (*get_window_insets)(void *activity, int32_t insets_type, int32_t out_ltrb[4]);
    bool (*is_soft_keyboard_visible)(void *activity);
    void (*show_soft_input)(void *activity, uint32_t flags);
    void (*hide_soft_input)(void *activity, uint32_t flags);
    void (*set_ime_editor_info)(void *activity, uint32_t input_type,
                                uint32_t action_id, uint32_t ime_options);
    /** Called on Java's main thread; the keyboard has the text when it returns. */
    void (*set_text_input_state)(void *activity, const char *mutf8, int32_t mutf8_len,
                                 int32_t sel_start, int32_t sel_end,
                                 int32_t comp_start, int32_t comp_end);
} LnvAndroidAgdkOps;
```

AGDK callback table supplied by `Lunivect::AndroidEntry` (`lunivect_android_entry`) so
`liblunivect.so` can invoke `GameActivity_*` helpers linked into the application's native
library without pulling `GameActivity.cpp` into `liblunivect.so`.

`size` must be at least `sizeof(LnvAndroidAgdkOps)` (v1) and every v1 callback must be non-NULL;
future trailing fields are gated by `size`. Applications using the default
`lunivect_android_entry` module do not populate this directly.
@stability experimental

#### `lnv_platform_android_attach_activity_ex`

```c
LNV_API LnvResult lnv_platform_android_attach_activity_ex(void *game_activity,
                                                          const LnvAndroidAgdkOps *ops);
```

Bind `game_activity` (a `GameActivity *`) and an optional validated AGDK callback table `ops`
to the calling native thread before `lnv_platform_create(..., LNV_PLATFORM_BACKEND_ANDROID, ...)`.

Passing `ops == NULL` is equivalent to `lnv_platform_android_attach_activity(game_activity)`
(soft keyboard, insets, and IME mirror calls return `LNV_ERR_UNSUPPORTED` if the bridge has no
table). When `ops != NULL`, `ops->size` must be at least the v1 struct size and every required
callback must be non-NULL or `LNV_ERR_INVALID_ARGUMENT` is returned. Passing
`game_activity == NULL` clears the current thread's binding.

@thread native-lunivect-thread
@ownership Borrows `game_activity`; copies `ops` internally when non-NULL.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_UNSUPPORTED on non-Android platforms.
@stability experimental

#### `lnv_platform_android_app_data_dir`

```c
LNV_API LnvResult lnv_platform_android_app_data_dir(LnvPlatform *platform, char *buf, size_t cap,
                                                    size_t *out_len);
```

Copy the Android application's private internal data directory (`internalDataPath`, UTF-8)
for settings and caches (distinct from user documents opened via SAF).

If `buf` is NULL or `cap` is too small for the NUL-terminated path, writes the required byte
count (including NUL) to `*out_len` (when non-NULL) and returns `LNV_ERR_LIMIT_EXCEEDED`.

@thread platform-thread
@ownership Borrows `platform`; writes into caller-owned `buf`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION,
        LNV_ERR_LIMIT_EXCEEDED, or LNV_ERR_UNSUPPORTED on non-Android platforms.
@stability experimental

#### `lnv_platform_android_entry_start`

```c
LNV_API LnvResult lnv_platform_android_entry_start(void *game_activity,
                                                   const void *saved_state,
                                                   size_t saved_state_size,
                                                   const LnvAndroidAgdkOps *ops,
                                                   void (*main_fn)(void *game_activity,
                                                                   const void *saved_state,
                                                                   size_t saved_state_size));
```

Default Android entry bridge invoked by `GameActivity_onCreate` in `lunivect_android_entry`.
Validates and copies the required `ops` table, installs lifecycle/input callbacks on
`game_activity`, copies `saved_state`, and spawns the native Lunivect thread running `main_fn`.
@thread android-ui-thread (inside `GameActivity_onCreate`)
@ownership Borrows `game_activity` and `ops` (table copied internally); copies `saved_state`.
@return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO,
        or LNV_ERR_UNSUPPORTED on non-Android platforms.
@stability experimental

## `lunivect/platform_ios.h`

Lunivect iOS entry point (RFC-0025 §3.1.2, T7-IOS-01). In Lunivect::App.
SPDX-License-Identifier: MIT

iOS starts a program with `UIApplicationMain`, which has the main thread from then on and never returns it. So there is no loop to
write: `lnv_ios_main` starts UIKit, asks for the application once there is a window, and looks at it whenever the display wants a frame.
A program for all systems has both:

    static LnvResult make(void *user, LnvApp **out_app) { ... lnv_app_create ... lnv_window_create ... }

    int main(int argc, char **argv)
    {
    #if defined(LNV_PLATFORM_IOS)
        return lnv_ios_main(argc, argv, make, NULL, NULL) == LNV_OK ? 0 : 1;
    #else
        LnvApp *app = NULL;
        if (make(NULL, &app) != LNV_OK) return 1;
        lnv_app_run(app);
        lnv_app_destroy(app);
        return 0;
    #endif
    }

What the Info.plist needs is in docs/guides/08-ios.md; examples/device-test has a complete one.

#### `LnvIosInitFn`

```c
typedef LnvResult (*LnvIosInitFn)(void *user, LnvApp **out_app);
```

Create the context, the application and its window, and give the application back.

Called once, on the main thread, when the program comes to the front for the first time: the window then has its size, and the GPU may be
used. A program that the system starts in the background gets this call later, or never.
@return LNV_OK with `*out_app` set. Anything else ends the process with exit code 1, after the reason has been logged: there is
        nothing that could be shown.
@stability experimental

#### `LnvIosShutdownFn`

```c
typedef void (*LnvIosShutdownFn)(void *user, LnvApp *app);
```

Destroy what `LnvIosInitFn` has made, `app` included. Called once, before the process ends. An application that the user leaves is not
ended but put into the background, and iOS may end it there without another word: save when LNV_EVENT_WILL_ENTER_BACKGROUND comes, not
here.
@stability experimental

#### `lnv_ios_main`

```c
LNV_API LnvResult lnv_ios_main(int argc, char **argv, LnvIosInitFn init_fn, LnvIosShutdownFn shutdown_fn, void *user);
```

Start UIKit (`UIApplicationMain`), call `init_fn`, and drive `lnv_app_poll` from the display's callback without ever blocking the run
loop. While nothing changes the callback is stopped, and in the background nothing is called and nothing is given to the GPU.

`lnv_app_quit`, and closing the last window, call `shutdown_fn` and end the process with exit code 0. Apple wants applications not to
do that by themselves; it is there for tools and tests. `lnv_app_run` returns LNV_ERR_UNSUPPORTED on iOS.

@param shutdown_fn NULL: the application is destroyed with lnv_app_destroy.
@param user Passed to both functions.
@thread main-thread (becomes the owner thread for LnvContext / LnvPlatform / LnvApp)
@ownership `init_fn` creates `*out_app`; `shutdown_fn` (or default cleanup) destroys it.
@return Does not return on iOS once UIApplicationMain starts. LNV_ERR_INVALID_ARGUMENT (`init_fn` is NULL), LNV_ERR_WRONG_THREAD (not
        the main thread), LNV_ERR_BUSY (called twice), LNV_ERR_UNSUPPORTED on all other systems.
@stability experimental
