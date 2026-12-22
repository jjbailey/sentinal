/*
 * pcrefind.c
 * Program to find files matching Perl-compatible regular expressions.
 *
 * Copyright (c) 2021-2026 jjb
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found
 * in the root directory of this source tree.
 */

#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <getopt.h>
#include <string.h>
#include "sentinal.h"
#include "basename.h"

static void help(char *);

static struct option long_options[] = {
	{ "dirs", no_argument, NULL, 'd' },
	{ "files", no_argument, NULL, 'f' },
	{ "name", no_argument, NULL, 'n' },
	{ "xdev", no_argument, NULL, 'x' },
	{ "version", no_argument, NULL, 'V' },
	{ "help", no_argument, NULL, 'h' },
	{ 0, 0, 0, 0 }
};

static bool opt_dirs = false;
static bool opt_files = false;
static bool opt_names = false;
static bool opt_crossfs = true;

int main(int argc, char *argv[])
{
	char   *myname;
	int     c;
	int     index = 0;
	struct thread_info ti;							/* so we can use pcrecompile.c */
	uint32_t pcrefind(struct thread_info *, bool, char *);

	myname = base(argv[0]);

	while(1) {
		c = getopt_long(argc, argv, "dfnxVh?", long_options, &index);

		if(c == -1)									/* end of options */
			break;

		switch (c) {

		case 'd':									/* list directories */
			opt_dirs = true;
			break;

		case 'f':									/* list files */
			opt_files = true;
			break;

		case 'n':									/* check basename, not full path */
			opt_names = true;
			break;

		case 'x':									/* don't descend into other filesystems */
			opt_crossfs = false;
			break;

		case 'V':									/* print version */
			fprintf(stdout, "%s: version %s\n", myname, VERSION_STRING);
			exit(EXIT_SUCCESS);

		case 'h':									/* print usage */
		case '?':
			help(argv[0]);
			exit(EXIT_SUCCESS);
		}
	}

	if(optind >= argc) {
		help(argv[0]);
		exit(EXIT_FAILURE);
	}

	memset(&ti, '\0', sizeof(struct thread_info));

	ti.ti_section = myname;
	ti.ti_pcrestr = argv[optind++];

	if(IS_NULL(ti.ti_pcrestr)) {
		help(argv[0]);
		exit(EXIT_FAILURE);
	}

	if(optind >= argc) {
		help(argv[0]);
		exit(EXIT_FAILURE);
	}

	/* find everything if not given specifics */

	if(!(opt_dirs || opt_files))
		opt_dirs = opt_files = true;

	/* TODO: consider adding this as an option */
	ti.ti_symlinks = false;

	if(pcrecompile(&ti) == false)
		exit(EXIT_FAILURE);

	while(optind < argc)
		pcrefind(&ti, true, argv[optind++]);

	exit(EXIT_SUCCESS);
}

uint32_t pcrefind(struct thread_info *ti, bool top, char *dir)
{
	DIR    *dirp;
	char    filename[PATH_MAX];						/* full pathname */
	struct dirent *dp;
	struct stat stbuf;								/* file status */
	uint32_t entries = 0;							/* file entries */

	if(IS_NULL(dir))
		return (0);

	if(*dir == '/' && *(dir + 1) == '/')			/* find started at / */
		dir++;

	if(top) {										/* reset */
		if(stat(dir, &stbuf) == -1) {
			fprintf(stderr, "%s: cannot stat: %s\n", ti->ti_section, dir);
			return (0);
		}

		ti->ti_dev = stbuf.st_dev;					/* save mountpoint device */
	}

	/* test the directory itself */

	if(opt_dirs)
		if(pcrematch(ti, opt_names ? base(dir) : dir)) {
			fprintf(stdout, "%s\n", dir);
			entries++;
		}

	if((dirp = opendir(dir)) == NULL) {
		fprintf(stderr, "%s: cannot open directory: %s: %s\n", ti->ti_section, dir,
				strerror(errno));

		return (entries);
	}

	/* test the files */

	while((dp = readdir(dirp))) {
		if(MY_DIR(dp->d_name) || MY_PARENT(dp->d_name))
			continue;

		if(snprintf(filename, PATH_MAX, "%s/%s", dir, dp->d_name) >= PATH_MAX) {
			fprintf(stderr, "%s: path too long: %s/%s\n", ti->ti_section, dir,
					dp->d_name);
			continue;
		}

		if(lstat(filename, &stbuf) == -1)
			continue;

		if(S_ISLNK(stbuf.st_mode) && !ti->ti_symlinks)
			continue;

		if(S_ISDIR(stbuf.st_mode)) {
			if(stbuf.st_dev == ti->ti_dev || opt_crossfs)
				entries += pcrefind(ti, false, filename);

			continue;
		}

		if(opt_files)
			if(pcrematch(ti, opt_names ? base(filename) : filename)) {
				fprintf(stdout, "%s\n", filename);
				entries++;
			}
	}

	closedir(dirp);
	return (entries);
}

static void help(char *prog)
{
	char   *p = base(prog);

	fprintf(stderr, "\nUsage:\n\n");
	fprintf(stderr, "Find files and directories matching pcre:\n");
	fprintf(stderr, "%s <pcre> <dir> [ <dir> ... ]\n", p);
	fprintf(stderr, "\n");
	fprintf(stderr, "Find files or directories matching pcre:\n");
	fprintf(stderr, "%s [ -f|--files ] <pcre> <dir> [ <dir> ... ]\n", p);
	fprintf(stderr, "%s [ -d|--dirs ] <pcre> <dir> [ <dir> ... ]\n", p);
	fprintf(stderr, "\n");
	fprintf(stderr, "Find files by name only (ala find dir -name):\n");
	fprintf(stderr, "%s [ -n|--name ] <pcre> <dir> [ <dir> ... ]\n", p);
	fprintf(stderr, "\n");
	fprintf(stderr, "Do not cross filesystems (ala find dir -xdev):\n");
	fprintf(stderr, "%s [ -x|--xdev ] <pcre> <dir> [ <dir> ... ]\n", p);
	fprintf(stderr, "\n");
	fprintf(stderr, "Print the program version, exit:\n");
	fprintf(stderr, "%s -V|--version\n", p);
	fprintf(stderr, "\n");
	fprintf(stderr, "%s does not follow symlinks\n\n", p);
}

/* vim: set tabstop=4 shiftwidth=4 noexpandtab: */
