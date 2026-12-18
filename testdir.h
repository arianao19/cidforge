#ifndef CF_TESTDIR_H
#define CF_TESTDIR_H

// A private scratch directory for a test, and its removal. Include after
// the system headers and os.h. rm_rf never follows a symbolic link: it
// removes the link, not what it points to.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// mkdtemp makes a new directory only we can enter, so nothing planted at
// a guessable name beforehand is used. Windows has no mkdtemp: there the
// name, under %TEMP%, only has to be new.
static void testdir_make(char *out, size_t cap, const char *name)
{
#ifdef _WIN32
    const char *tmp = getenv("TEMP");
    snprintf(out, cap, "%s/%s.%ld", tmp && *tmp ? tmp : ".", name,
             (long)getpid());
    if (mkdir(out, 0700) != 0) {
        perror(out);
        exit(1);
    }
#else
    const char *tmp = getenv("TMPDIR");
    snprintf(out, cap, "%s/%s.XXXXXX", tmp && *tmp ? tmp : "/tmp", name);
    if (!mkdtemp(out)) {
        perror(out);
        exit(1);
    }
#endif
}

static void rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    DIR *d = S_ISDIR(st.st_mode) ? opendir(path) : NULL;
    if (!d) {
        unlink(path);
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char sub[4096];
        snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
        rm_rf(sub);
    }
    closedir(d);
    rmdir(path);
}

#endif
