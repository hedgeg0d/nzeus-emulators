/* Per-core save state paths. Battery RAM and old unlabelled states stay untouched. */
#ifndef NZEUS_STATE_PATHS_H
#define NZEUS_STATE_PATHS_H
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>

static inline int state_core_dir(char *out, size_t n, const char *save_dir, const char *core)
{
	const char *name = strrchr(core, '/');
	name = name ? name + 1 : core;
	if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) return -1;
	int len = snprintf(out, n, "%s/.states/%s", save_dir, name);
	return len < 0 || (size_t)len >= n ? -1 : 0;
}

static inline int state_make_dirs(const char *save_dir, const char *core_dir)
{
	char dir[2048];
	int len = snprintf(dir, sizeof dir, "%s/.states", save_dir);
	if (len < 0 || (size_t)len >= sizeof dir) return -1;
	if (mkdir(dir, 0755) && errno != EEXIST) return -1;
	if (mkdir(core_dir, 0755) && errno != EEXIST) return -1;
	return 0;
}
#endif
