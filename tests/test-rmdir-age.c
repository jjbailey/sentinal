/* Verify that a stale directory snapshot cannot bypass the final age check. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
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
	char path[PATH_MAX];
	char scratch[PATH_MAX];
	struct stat snapshot;
	struct stat current;
	struct timespec old[2];
	struct thread_info ti = {0};
	int fd;

	CHECK(argc == 2);
	ti.ti_dirname = argv[1];
	ti.ti_section = "recheck";
	ti.ti_expire = ONE_DAY;
	ti.ti_terse = true;
	CHECK(mkdir(ti.ti_dirname, 0700) == 0);
	CHECK(snprintf(path, sizeof(path), "%s/scratch", ti.ti_dirname) < sizeof(path));
	CHECK(snprintf(scratch, sizeof(scratch), "%s/file", path) < sizeof(scratch));
	CHECK(mkdir(path, 0700) == 0);
	old[0].tv_sec = old[1].tv_sec = time(NULL) - 3 * ONE_DAY;
	old[0].tv_nsec = old[1].tv_nsec = 0;
	CHECK(utimensat(AT_FDCWD, path, old, 0) == 0);
	CHECK(stat(path, &snapshot) == 0);
	CHECK(difftime(time(NULL), snapshot.st_mtim.tv_sec) > ti.ti_expire);

	/* Simulate use after discovery: the directory is empty again, but fresh. */
	CHECK((fd = open(scratch, O_CREAT | O_WRONLY, 0600)) >= 0);
	CHECK(close(fd) == 0);
	CHECK(unlink(scratch) == 0);
	CHECK(!rmfile(&ti, path, "rmdir"));
	CHECK(stat(path, &current) == 0 && S_ISDIR(current.st_mode));

	/* The same directory is removable once old, or without an age requirement. */
	CHECK(utimensat(AT_FDCWD, path, old, 0) == 0);
	CHECK(rmfile(&ti, path, "rmdir"));
	CHECK(mkdir(path, 0700) == 0);
	ti.ti_expire = 0;
	CHECK(rmfile(&ti, path, "rmdir"));
	CHECK(rmdir(ti.ti_dirname) == 0);
	return (EXIT_SUCCESS);
}
