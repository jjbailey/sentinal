/*
 * sentinalpipe.c
 * The purpose of this program is to prevent SIGPIPE from being sent
 * to processes writing to pipes.  Keep pipes given in the INI file,
 * if they exist, always open for reading.
 *
 * Copyright (c) 2021-2026 jjb
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found
 * in the root directory of this source tree.
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <libgen.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sentinal.h"
#include "basename.h"
#include "ini.h"

struct pipeinfo {
	char   *pi_pipename;							/* FIFO name */
	int     pi_fd;									/* fd from open(2) */
};

static struct pipeinfo pipelist[MAXSECT];			/* list of pipes and open fds */
static volatile sig_atomic_t stop_requested;		/* delayed exit on service restart */

static void help(char *);
static void pipeopen(int);
static void sigcatch(int);
static void systemd_signals(void);

static struct option long_options[] = {
	{ "ini-file", required_argument, NULL, 'f' },
	{ "version", no_argument, NULL, 'V' },
	{ "help", no_argument, NULL, 'h' },
	{ 0, 0, 0, 0 }
};

int main(int argc, char *argv[])
{
	char    filename[PATH_MAX];						/* full pathname */
	char    inifile[PATH_MAX];						/* ini file name */
	char    inipath[PATH_MAX];						/* real path to file */
	char   *my_ini(ini_t *, char *, char *);
	char   *my_inipath(ini_t *, char *, char *);
	char   *myname;
	char   *p1, *p2;
	char    rbuf[PATH_MAX];
	char   *sections[MAXSECT];						/* section names */
	char    tbuf[PATH_MAX];
	FILE   *inifp;									/* stream over inifd */
	ini_t  *inidata;								/* loaded ini data */
	int     c;
	int     get_sections(ini_t *, int, char **);
	int     i;
	int     index = 0;
	int     inifd;									/* file descriptor */
	int     nsect;									/* number of sections found */

	myname = base(argv[0]);

	*inifile = '\0';

	while(1) {
		c = getopt_long(argc, argv, "f:Vh?", long_options, &index);

		if(c == -1)									/* end of options */
			break;

		switch (c) {

		case 'V':									/* print version */
			fprintf(stdout, "%s: version %s\n", myname, VERSION_STRING);
			exit(EXIT_SUCCESS);

		case 'f':									/* INI file name */
			fullpath("/opt/sentinal/etc", optarg, inifile);
			break;

		case 'h':									/* print usage */
		case '?':
			help(myname);
			exit(EXIT_SUCCESS);
		}
	}

	if(IS_NULL(inifile)) {
		help(myname);
		exit(EXIT_FAILURE);
	}

	/*
	 * same trust rules as sentinal: the two read the same INI file
	 * parse the descriptor we just validated -- do not reopen by name
	 */

	if((inifd = openini(myname, inifile, inipath)) == -1)
		exit(EXIT_FAILURE);

	if((inifp = fdopen(inifd, "rb")) == NULL) {
		fprintf(stderr, "%s: can't load %s\n", myname, inipath);
		close(inifd);
		exit(EXIT_FAILURE);
	}

	if((inidata = ini_load_fp(inifp)) == NULL) {	/* closes inifp */
		fprintf(stderr, "%s: can't load %s\n", myname, inipath);
		exit(EXIT_FAILURE);
	}

	if((nsect = get_sections(inidata, MAXSECT, sections)) == 0) {
		fprintf(stderr, "%s: nothing to do\n", myname);
		exit(EXIT_FAILURE);
	}

	if(nsect < 0) {
		fprintf(stderr, "%s: too many sections\n", myname);
		exit(EXIT_FAILURE);
	}

	rlimit(MAXFILES);								/* limit the number of open files */

	for(i = 0; i < nsect; i++) {
		p1 = my_inipath(inidata, sections[i], "dirname");
		p2 = my_inipath(inidata, sections[i], "pipename");

		if(IS_NULL(p1) || IS_NULL(p2)) {
			/*
			 * dirname missing: error
			 * pipename missing: error or section has no worker
			 * either way, skip
			 */

			fprintf(stderr, "%s: missing dirname or pipename\n", sections[i]);
			continue;
		}

		if(strstr(p2, "..")) {
			fprintf(stderr, "%s: bad pipename\n", sections[i]);
			continue;
		}

		fullpath(p1, p2, tbuf);

		if(realpath(dirname(tbuf), rbuf) == NULL) {
			/* ignore broken path */
			fprintf(stderr, "%s: missing or bad pipedir\n", sections[i]);
			continue;
		}

		fullpath(rbuf, base(p2), filename);
		pipelist[i].pi_pipename = strndup(filename, PATH_MAX - 1);

		if(IS_NULL(pipelist[i].pi_pipename)) {
			fprintf(stderr, "%s: out of memory\n", myname);
			exit(EXIT_FAILURE);
		}

		pipelist[i].pi_fd = EOF;

		fprintf(stderr, "monitor %s\n", pipelist[i].pi_pipename);
	}

	systemd_signals();

	for(;;) {
		if(stop_requested) {
			fprintf(stderr, "exiting in 10s...\n");
			sleep(10);								/* give sentinal 10s */
			exit(EXIT_SUCCESS);
		}

		for(i = 0; i < nsect; i++)
			pipeopen(i);

		if(stop_requested)
			continue;

		sleep(ONE_MINUTE);
	}

	/* notreached */
	exit(EXIT_SUCCESS);
}

static void pipeopen(int i)
{
	/* keep pipes open by opening a new fd before closing the old fd */

	int     savefd = pipelist[i].pi_fd;				/* save open fd */
	int     newfd;
	struct stat st;

	if(IS_NULL(pipelist[i].pi_pipename))			/* INI file error */
		return;

	if(lstat(pipelist[i].pi_pipename, &st) == -1 || !S_ISFIFO(st.st_mode)) {
		/* not yet created or gone missing */

		if(savefd != EOF)
			close(savefd);

		pipelist[i].pi_fd = EOF;
		return;
	}

	/* O_NOFOLLOW and fstat: a symlink or file swapped in after lstat */

	newfd = open(pipelist[i].pi_pipename, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);

	if(newfd != -1 && (fstat(newfd, &st) == -1 || !S_ISFIFO(st.st_mode))) {
		close(newfd);
		newfd = -1;
	}

	if(newfd == -1) {
		/* keep the existing reader if a replacement open fails */
		pipelist[i].pi_fd = savefd;
		return;
	}

	pipelist[i].pi_fd = newfd;

	if(savefd != EOF)								/* close saved fd */
		close(savefd);
}

static void systemd_signals(void)
{
	/* catch signals sent by systemctl commands */

	int     i;
	struct sigaction sacatch;

	memset(&sacatch, 0, sizeof(sacatch));
	sacatch.sa_handler = sigcatch;
	sigemptyset(&sacatch.sa_mask);
	sacatch.sa_flags = 0;

	for(i = 0; i < 2; i++)
		sigaction((i == 0) ? SIGHUP : SIGTERM, &sacatch, NULL);
}

static void sigcatch(int sig)
{
	/*
	 * keep pipes open for application restarts, e.g., if someone runs:
	 * systemctl restart sentinal sentinalpipe
	 * give sentinal time to restart
	 */

	if(sig == SIGHUP || sig == SIGTERM)				/* systemd reload/restart */
		stop_requested = sig;
}

static void help(char *prog)
{
	fprintf(stderr, "Usage: %s -f ini-file [-V]\n", base(prog));
	fprintf(stderr,
			" -f, --ini-file   INI file, full path or relative to /opt/sentinal/etc\n");
	fprintf(stderr, " -V, --version    print version number, exit\n");
	fprintf(stderr, " -?, --help       this message\n");
}

/* vim: set tabstop=4 shiftwidth=4 noexpandtab: */
