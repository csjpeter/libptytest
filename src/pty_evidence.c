/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (c) 2026 Peter Csaszar (Császár Péter) */
/* Created: 2026-12-12 */
/* The evidence of a failed assertion: the report and the screen written to files. */
/**
 * @file pty_evidence.c
 * @brief pty_save_evidence(): the file system edge of a failed assertion.
 *
 * The comparison (pty_compare.c) decides what differs and words the report;
 * this file only puts the report and the screen into a directory.  The two
 * change for different reasons, so they live apart.
 */

#define _XOPEN_SOURCE 700

#include "pty_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ── Evidence ────────────────────────────────────────────────────────── */

/* Creates dir if needed and opens it; -1 with errno set.  Whoever else can
 * write in a directory can plant links under the predictable evidence names,
 * so a symlink, a directory of another user and one writable by group or
 * others are refused.  The files are then opened relative to the descriptor:
 * what was checked is what is written into. */
static int evidence_dir(const char *dir) {
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    /* "link/" would be followed despite O_NOFOLLOW. */
    size_t len = strlen(dir);
    while (len > 1 && dir[len - 1] == '/') len--;
    char *path = strndup(dir, len);
    if (!path) return -1;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int e = errno;
    free(path);
    errno = e;
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        e = errno;
    } else if (st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH))) {
        e = EPERM;
    } else {
        return fd;
    }
    close(fd);
    errno = e;
    return -1;
}

/* Opens NAME.SUFFIX in the directory dirfd for writing, never through a
 * symlink; NULL with errno set. */
static FILE *evidence_file(int dirfd, const char *name, const char *suffix) {
    size_t len = strlen(name) + strlen(suffix) + 2;
    char *file = malloc(len);
    if (!file) return NULL;
    snprintf(file, len, "%s.%s", name, suffix);
    int fd = openat(dirfd, file,
                    O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    int e = errno;
    free(file);
    errno = e;
    if (fd < 0) return NULL;
    FILE *fp = fdopen(fd, "w");
    if (!fp) {
        e = errno;
        close(fd);
        errno = e;
    }
    return fp;
}

/* Closes fp; -1 if anything written to it was lost. */
static int close_checked(FILE *fp) {
    int bad = ferror(fp);
    if (fclose(fp) != 0) return -1;
    if (bad) { errno = EIO; return -1; }
    return 0;
}

static int write_evidence(PtySession *s, int dfd, const char *name,
                          const char *text) {
    FILE *fp = evidence_file(dfd, name, "report.txt");
    if (!fp) return -1;
    fputs(text ? text : "", fp);
    if (text && *text && text[strlen(text) - 1] != '\n') fputc('\n', fp);
    if (close_checked(fp) != 0) return -1;

    fp = evidence_file(dfd, name, "screen.txt");
    if (!fp) return -1;
    pty_screen_dump(s, fp);
    if (close_checked(fp) != 0) return -1;

    fp = evidence_file(dfd, name, "screen.ansi");
    if (!fp) return -1;
    pty_screen_dump_ansi(s, fp);
    return close_checked(fp);
}

int pty_save_evidence(PtySession *s, const char *dir, const char *name,
                      const char *text) {
    if (!s || !s->screen || !dir || !*dir || !name || !*name || strchr(name, '/')) {
        errno = EINVAL;
        return -1;
    }
    int dfd = evidence_dir(dir);
    if (dfd < 0) return -1;
    int rc = write_evidence(s, dfd, name, text);
    int e = errno;
    close(dfd);
    errno = e;
    return rc;
}
