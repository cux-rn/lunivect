/*
 * Lunivect Core - file paths as text (design: RFC-0039 section 5).
 * SPDX-License-Identifier: MIT
 *
 * Nothing here touches the disk. The rules are those of the system the program runs on:
 *
 * Windows: both '/' and '\' separate names. The roots are "C:/", "//server/share" and "/", the root of the current
 * drive.
 *   - "\\?\C:\a" and "\\?\UNC\server\share\a" are "C:/a" and "//server/share/a". Windows takes what is behind this prefix
 *     more literally: '/' does not separate names there, so use lnv_file_path_normalize, which removes it, before you add
 *     something; and "NUL" is a file there, but a device without it. Where the path without the prefix would be another
 *     file (names that end with '.' or ' ', and ".." above the root), lnv_file_path_normalize refuses it.
 *   - Not paths of files: devices ("\\.\pipe\a", "//server/pipe/a", "\\?\Volume{...}\a", "\??\a"), and "//server" without
 *     a share directly behind it ("//server", "//server//share", "///server/share").
 *   - "C:a" and "C:" mean the folder that some program last used on drive C, and "a.txt:b" is a hidden second content of
 *     the file "a.txt". Almost always this is a mistake.
 *   lnv_file_path_normalize and lnv_file_path_relative refuse all of these, lnv_file_path_append most (see there).
 * Other systems: only '/' separates names, the only root is "/", every other character can be a part of a name.
 *
 * The results use '/', as all paths from Lunivect do; lnv_file_path_to_native changes that for display.
 *
 * Names are not checked: a path can still contain "..", or a name that Windows does not allow ("NUL", "a?", "a."). Use
 * lnv_path_normalize for a name that comes from a file or from the network. If such a name may contain "..", append it to
 * the folder, normalize the result, and see whether that is still inside the normalized folder ("/music2/a" is not inside
 * "/music"). Then open the normalized path, not the text that you began with.
 *
 * lnv_path_* (without "file") are vector paths, except lnv_path_normalize.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_FILE_PATH_H
#define LUNIVECT_CORE_FILE_PATH_H

#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

#define LNV_FILE_PATH_MAX_BYTES 4096u

/*
 * The parts of a path. They look at the text only: the parent of "a/.." is "a". Use lnv_file_path_normalize first if
 * the path can contain "..". '/' at the end does not count: "a/b/" is "a/b".
 */

/** The last part: "a/b.txt" -> "b.txt", "a/b/" -> "b"; empty for a root ("/", "C:/", "//server/share"), for "", and on Windows for "C:" and what is not a path of a file. @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_name(LnvStr path);
/** Without the dot: "a.tar.gz" -> "gz"; empty for "a", "a." and ".profile" (dots at the start of a name do not count), and on Windows for a name with ':', whose ending says nothing about the file. @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_extension(LnvStr path);
/** The name without the extension and its dot: "a.tar.gz" -> "a.tar". The whole name if the extension is empty: "a." -> "a.", ".profile" -> ".profile". @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_stem(LnvStr path);
/** The path without its last part: "a/b.txt" -> "a", "/a" -> "/", "C:/a" -> "C:/", "//server/share/a" -> "//server/share", "C:a" -> "C:"; empty if that leaves nothing ("a") and if lnv_file_path_name is empty ("/"). @thread any-thread @ownership Borrowed from `path`. @return Part of `path`. @stability experimental */
LNV_API LnvStr lnv_file_path_parent(LnvStr path);
/** Windows: "C:/a" and "//server/share/a" are absolute; "/a", "C:a", "//server" and devices are not. Elsewhere: starts with '/'. @thread any-thread @ownership Borrows `path`. @return true if absolute. @stability experimental */
LNV_API bool lnv_file_path_is_absolute(LnvStr path);

/**
 * Add '/' if needed (not to an empty path), then `name`, to the path in `path`. `name` can have several parts, and ".."
 * is allowed: check names that come from outside with lnv_path_normalize first. An empty `name` changes nothing.
 * So that joining cannot lead somewhere else entirely, `name` must not start with a separator. On Windows it must not
 * contain ':' either ("C:/a", "C:a", "a:b"), nothing can be added to "C:", and "/" and "??/a" do not become a device.
 * @thread owner-thread (`path` is unsynchronized)
 * @param path  Not checked, apart from "C:".
 * @param name  UTF-8 without U+0000. Can be a part of `path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_OVERFLOW. On failure `path` is unchanged.
 * @ownership Borrows `name`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_append(LnvStrBuf *path, LnvStr name);

/**
 * The same path in one spelling: '/' only, no "." or empty parts, ".." resolved where possible, no '/' at the end (but
 * "/" and "C:/"), on Windows an upper-case drive letter and no \\?\ prefix. "" becomes ".". ".." above a root is
 * dropped; at the start of a relative path it stays: "a/../../b" -> "../b".
 * Works on the text alone: if a part before ".." is a link, the result can be another place than what the system finds.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (invalid UTF-8, U+0000; on Windows a device, "//server", "C:a", ':' in a
 *         name), LNV_ERR_LIMIT_EXCEEDED (longer than LNV_FILE_PATH_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. `path` must not be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_normalize(LnvStr path, LnvStrBuf *out);

/**
 * How to get from the folder `from` to `path`: ("/a/b", "/a/c/d") -> "../c/d"; "." if they are the same.
 * Both must be absolute, or both relative to the same folder, or both start at the root of the current drive ("/a" on
 * Windows). Names are compared exactly, so on a disk that ignores case the way can be longer than needed, but it
 * leads there; on Windows the drive letter, server and share are compared without regard to the case of A-Z.
 * Works on the text alone, as lnv_file_path_normalize does: if `from` is or contains a link, the system can start from
 * another place, and does not get to `path`.
 * @thread any-thread
 * @return LNV_OK, LNV_ERR_NOT_FOUND (there is no way: another drive or share, or `from` starts with more ".."),
 *         LNV_ERR_INVALID_ARGUMENT (one absolute and one not, or as lnv_file_path_normalize), LNV_ERR_LIMIT_EXCEEDED
 *         (a path or the result is longer than LNV_FILE_PATH_MAX_BYTES), LNV_ERR_OUT_OF_MEMORY.
 * @ownership Replaces the content of `out`; on failure it is empty. Neither path may be a part of `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_file_path_relative(LnvStr from, LnvStr path, LnvStrBuf *out);

/** Replace '/' by '\' on Windows, for display and for other programs; does nothing elsewhere. @thread owner-thread (`path` is unsynchronized) @ownership Changes `path` in place. @return None. @stability experimental */
LNV_API void lnv_file_path_to_native(LnvStrBuf *path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_FILE_PATH_H */
