/* Verify that findmnt() never leaves a stale or uninitialized mountpoint. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include "sentinal.h"

bool dryrun = false;

#define CHECK(expr) do { \
	if(!(expr)) { \
		fprintf(stderr, "line %d: %s\n", __LINE__, #expr); \
		return (EXIT_FAILURE); \
	} \
} while(0)

int main(int argc, char **argv)
{
	char missing[PATH_MAX];
	char mountdir[PATH_MAX];
	struct statvfs svbuf;

	CHECK(argc == 2);

	/* an existing directory resolves to a mountpoint statvfs accepts */
	CHECK(findmnt(argv[1], mountdir) == mountdir);
	CHECK(*mountdir == '/');
	CHECK(statvfs(mountdir, &svbuf) == 0);

	/* a missing directory fails and leaves an empty string, not garbage */
	CHECK(snprintf(missing, sizeof(missing), "%s/missing", argv[1]) < (int)sizeof(missing));
	memset(mountdir, 'x', sizeof(mountdir));
	CHECK(findmnt(missing, mountdir) == NULL);
	CHECK(*mountdir == '\0');

	return (EXIT_SUCCESS);
}
