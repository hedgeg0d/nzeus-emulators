#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "state_paths.h"

int main(int argc, char **argv)
{
	char a[2048], b[2048], path[2100];
	struct stat st;
	assert(argc == 2);
	assert(state_core_dir(a, sizeof a, argv[1], "retro-gwenesis") == 0);
	assert(state_core_dir(b, sizeof b, argv[1], "retro-genesis-plus-gx") == 0);
	assert(strcmp(a, b));
	assert(state_make_dirs(argv[1], a) == 0);
	assert(state_make_dirs(argv[1], b) == 0);
	assert(state_make_dirs(argv[1], a) == 0);
	snprintf(path, sizeof path, "%s/Sonic.md.st1", a);
	FILE *f = fopen(path, "wb"); assert(f); fputs("state", f); fclose(f);
	snprintf(path, sizeof path, "%s/Sonic.md.st1", b);
	assert(stat(path, &st) != 0);
	assert(state_core_dir(a, 4, argv[1], "core") != 0);
	assert(state_core_dir(a, sizeof a, argv[1], "..") != 0);
	assert(state_core_dir(a, sizeof a, argv[1], "/cores/core.so") == 0);
	assert(strstr(a, "/.states/core.so"));
	return 0;
}
