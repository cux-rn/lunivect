/*
 * Lunivect - tests: a folder of its own on the disk, and the system calls to fill it.
 * SPDX-License-Identifier: MIT
 *
 * Nothing here uses the functions under test. Paths are absolute UTF-8 with '/', of any length, and are taken literally:
 * "a." and "NUL" can be made on Windows too.
 */
#ifndef LUNIVECT_TESTS_FILES_FIXTURE_H
#define LUNIVECT_TESTS_FILES_FIXTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FILES_PATH_MAX 6000

typedef struct FilesFolder {
    char path[400];
    bool made;
} FilesFolder;

/* A new empty folder "<temporary files>/lnv_<tag>_<process, or something random>". */
bool files_folder_begin(FilesFolder *f, const char *tag);
/* Deletes it with everything in it, and never goes through a link. */
void files_folder_end(FilesFolder *f);
/* The folder that was begun last, "" after it has ended; and how often that has changed. For the guard of files_faults.h. */
extern char files_folder_now[400];
extern unsigned files_folder_changes;
/* The same, with the new folder as the current one: if "" or a relative path is taken for something that it is not, it is in
 * there. A test never passes a path outside of its folder to a function that writes, not even one that must refuse it. */
bool files_folder_enter(FilesFolder *f, const char *tag);
bool files_folder_leave(FilesFolder *f);
bool files_chdir(const char *path);
/* "<folder>/<name>"; the text is good until the eighth call after this one. */
const char *files_in(const FilesFolder *f, const char *name);

bool files_make_dir(const char *path);
bool files_write(const char *path, const void *data, size_t size);
/* Size of the content, or -1. At most `cap` bytes go to `out`. */
int64_t files_read(const char *path, void *out, size_t cap);
/* The same with text; is this the whole content of the file? At most 64 bytes. */
bool files_put(const char *path, const char *text);
bool files_has(const char *path, const char *text);
/* Is there something with this name, a link that leads nowhere included? */
bool files_exists(const char *path);
bool files_is_link(const char *path);
bool files_remove(const char *path);
bool files_rename(const char *from, const char *to);
/* A symbolic link. Windows: false without the right to make one. `folder` matters on Windows only. */
bool files_symlink(const char *target, const char *path, bool folder);
/* A Windows junction, which needs no right; elsewhere a symbolic link. `target` is absolute. */
bool files_junction(const char *target, const char *path);
bool files_set_read_only(const char *path, bool read_only);
bool files_is_read_only(const char *path);
/* Windows only; elsewhere hidden files have a name with a dot in front. */
bool files_set_hidden(const char *path);
bool files_is_hidden(const char *path);
/* A second name for a file. */
bool files_hard_link(const char *file, const char *path);
/* Not every system lets every program do that: Android says EACCES to one that the shell has started. Tried once, in `folder`; if not,
 * says so once. Any other reason counts as "yes": then the test that needs it fails, and shows it. */
bool files_can_hard_link(const char *folder);
bool files_set_time(const char *path, int64_t unix_ns);
/* Any time; false if the file system cannot store it. */
bool files_set_seconds(const char *path, int64_t unix_seconds);
/* Makes the file larger, without using the space where the file system can do that. */
bool files_set_size(const char *path, int64_t bytes);
/* `folder` and names of 50 characters behind it, all of them made, so that `out` has at least `chars` characters. */
bool files_make_long(const char *folder, size_t chars, char *out, size_t cap);
/* A folder in the current folder. */
bool files_make_dir_here(const char *name);
bool files_remove_here(const char *name);
/* Files whose names are not valid Unicode; how many were made. */
int files_write_bad_names(const char *folder);
#if defined(_WIN32)
/* Runs this program again, without a window, in the same current folder, with only the test `name` and LNV_TEST_CHILD=`number`.
 * Its exit code, or -1. */
int files_run_child(const char *name, int number);
/* The target of a symbolic link as the system stores it ("\\??\\..." if it is not `relative`), for targets that files_symlink
 * cannot express. '\1' stands for a zero, '\2' for half of a character. A link to a folder has to be one already. */
bool files_symlink_raw(const char *target, bool relative, const char *path);
/* Opens a file or folder so that nobody else can. */
void *files_hold(const char *path);
/* Opens it for writing and deleting, and lets everybody else do the same. */
void *files_use(const char *path);
void files_release(void *held);
/* Makes it a reparse point that is no link, and takes that back. */
bool files_mark(const char *path, bool on);
/* The same with a tag that says it is a link, of a program that nobody knows. */
bool files_mark_link(const char *path, bool on);
#else
bool files_make_pipe(const char *path);
bool files_can_make_pipe(const char *folder);   /* as files_can_hard_link */
bool files_set_mode(const char *path, unsigned mode);
unsigned files_mode(const char *path);
bool files_is_root(void);
#endif
/* The number of names directly in a folder, or -1. */
int files_count(const char *path);

#endif
