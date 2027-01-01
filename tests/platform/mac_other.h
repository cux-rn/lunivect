/*
 * For tests on a Mac without a person: the other program, tests/platform/mac_other.m.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_PLATFORM_MAC_OTHER_H
#define LUNIVECT_TESTS_PLATFORM_MAC_OTHER_H

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct Other {
    pid_t pid;
    int in, out;
    char said[16384];
    size_t len;
} Other;

static inline void other_hear(Other *o)
{
    ssize_t n;
    if (o->pid <= 0) return;           /* the pipe is closed */
    while (o->len + 1u < sizeof(o->said) && (n = read(o->out, o->said + o->len, sizeof(o->said) - o->len - 1u)) > 0) o->len += (size_t)n;
    o->said[o->len] = '\0';
}

static inline bool other_said(Other *o, const char *line)
{
    char want[512];
    other_hear(o);
    (void)snprintf(want, sizeof(want), "%s\n", line);
    return strncmp(o->said, want, strlen(want)) == 0 || (strstr(o->said, want) != NULL && strstr(o->said, want)[-1] == '\n');
}

/* `args` ends with NULL. */
static inline bool other_start(Other *o, const char *const *args)
{
    char *argv[8] = {(char *)(uintptr_t)LNV_TEST_MAC_OTHER, NULL};
    posix_spawn_file_actions_t fa;
    int in[2], out[2], i, r;
    memset(o, 0, sizeof(*o));
    for (i = 0; args[i] != NULL && i < 6; ++i) argv[i + 1] = (char *)(uintptr_t)args[i];
    if (pipe(in) != 0) return false;
    if (pipe(out) != 0) return false;
    (void)posix_spawn_file_actions_init(&fa);
    (void)posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    (void)posix_spawn_file_actions_adddup2(&fa, out[1], 1);
    (void)posix_spawn_file_actions_addclose(&fa, in[1]);
    (void)posix_spawn_file_actions_addclose(&fa, out[0]);
    r = posix_spawn(&o->pid, LNV_TEST_MAC_OTHER, &fa, NULL, argv, environ);
    (void)posix_spawn_file_actions_destroy(&fa);
    (void)close(in[0]);
    (void)close(out[1]);
    o->in = in[1];
    o->out = out[0];
    (void)fcntl(o->out, F_SETFL, O_NONBLOCK);
    if (r != 0) o->pid = 0;
    return r == 0;
}

/* It ends when nothing holds its stdin any more; whoever wants to hear its last words waits before other_gone. */
static inline void other_gone(Other *o)
{
    int status;
    other_hear(o);
    (void)kill(o->pid, SIGKILL);
    (void)waitpid(o->pid, &status, 0);
    (void)close(o->out);
    o->pid = 0;
}

#endif
