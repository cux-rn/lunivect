/*
 * Lunivect Platform - the well-known folders of the user, and the trash (RFC-0039 section 8).
 * SPDX-License-Identifier: MIT
 *
 * Paths are UTF-8 as in lunivect/core/files.h: '/' on every system, any length up to LNV_FS_MAX_PATH_BYTES.
 *
 * @stability experimental
 */
#ifndef LUNIVECT_FOLDERS_H
#define LUNIVECT_FOLDERS_H

#include "lunivect/core/files.h"
#include "lunivect/core/text.h"
#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvFolder;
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

/**
 * Path of a well-known folder: absolute, with '/', none at the end. The folder may not exist yet; before writing to
 * CONFIG, DATA or CACHE call lnv_fs_make_dir with LNV_FS_PARENTS | LNV_FS_PRIVATE.
 * Linux: DESKTOP to VIDEOS are what the user has set in user-dirs.dirs. Android has CONFIG, DATA, CACHE and TEMP only;
 * use a file dialog for the files of the user. iOS has those, PROGRAM, and HOME and DOCUMENTS of the application alone: the
 * user sees DOCUMENTS in "Files" if the Info.plist allows it (UIFileSharingEnabled, LSSupportsOpeningDocumentsInPlace).
 * @thread any-thread (Android: platform-thread)
 * @param platform Needed on Android only; may be NULL elsewhere.
 * @param app_id   As in LnvSingleInstanceDesc ("com.example.player"): 1 to 128 letters, digits, '.', '_' and '-', no '.' at
 *                 the end, and no name that Windows reserves ("con", "con.x"). CONFIG, DATA and CACHE get a folder of this
 *                 name (not on Android: there they belong to the application already); ignored for the others.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (the user has no such folder), LNV_ERR_UNSUPPORTED (this system has none),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_DATA (the path is not valid Unicode), LNV_ERR_LIMIT_EXCEEDED (it is
 *         longer than LNV_FS_MAX_PATH_BYTES), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO. Android also: LNV_ERR_WRONG_THREAD,
 *         LNV_ERR_PRECONDITION (`platform` is not one of an activity).
 * @ownership Borrows `platform` and `app_id`; replaces the text in `out`, which is empty after a failure.
 * @stability experimental
 */
LNV_API LnvResult lnv_folder_path(LnvPlatform *platform, LnvFolder folder, const char *app_id, LnvStrBuf *out);

/**
 * Move a file, a link (not what it leads to) or a folder with everything in it to the trash of the user. Never deletes for
 * good: where there is no trash, or it does not take this, it returns LNV_ERR_UNSUPPORTED and leaves the file alone; the
 * application can then ask the user. That is so for: Android and iOS; many network drives; Flatpak and Snap when
 * org.freedesktop.portal.Trash is unavailable, declines, or cannot take the entry (such as a symbolic link, or a folder on
 * Snap where O_PATH descriptors are rejected); a file or folder larger than the whole trash; what is in the trash already.
 * In Flatpak and Snap, a read-only regular file cannot be opened read-write as the portal requires and returns
 * LNV_ERR_ACCESS_DENIED. Windows also: a
 * user who has turned the recycle bin off; a removable drive; a name in the path that ends with '.' or ' '; on many
 * volumes a path of more than 259 characters.
 * Linux: only what the trash itself lists counts as in it already. A file in a folder that is there is taken out of that
 * folder, and without the records in the folder "info" the user cannot restore anything: do not pass paths in there.
 * Shows no dialog. Windows: Explorer cannot undo it, but the user can restore the file from the recycle bin.
 * @thread any-thread (blocks)
 * @return LNV_OK, LNV_ERR_UNSUPPORTED, LNV_ERR_NOT_FOUND, LNV_ERR_ACCESS_DENIED, LNV_ERR_BUSY (another program uses it, or
 *         something is mounted there), LNV_ERR_NO_SPACE, LNV_ERR_INVALID_ARGUMENT (also: the root of a volume),
 *         LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FS_MAX_PATH_BYTES), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO.
 * @ownership Borrows `path`.
 * @stability experimental
 */
LNV_API LnvResult lnv_move_to_trash(const char *path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_FOLDERS_H */
