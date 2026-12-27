/*
 * sentinal.c
 * sentinal: Manage directory contents according to an INI file.
 *
 * Copyright (c) 2021-2026 jjb
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found
 * in the root directory of this source tree.
 *
 * examples of commands to monitor activity:
 *  # journalctl -f -n 20 -t sentinal
 *  # journalctl -f _SYSTEMD_UNIT=example.service
 *  $ ps -lT -p $(pidof sentinal)
 *  $ top -H -S -p $(echo $(pgrep sentinal) | sed 's/ /,/g')
 *  $ htop -d 5 -p $(echo $(pgrep sentinal) | sed 's/ /,/g')
 *  # lslocks -p $(pidof sentinal)
 *  # pmap -X $(pidof sentinal)
 *
 * clean up the systemd logs:
 *  journalctl --vacuum-time=2d
 */

#define	_GNU_SOURCE

#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>
#include "sentinal.h"
#include "basename.h"
#include "ini.h"

static bool create_pid_file(char *);
static void help(char *);
static bool init_thread_database(struct thread_info *);
static bool tablecollision(int);
static struct thread_info *threadcopy(struct thread_info *, char *);
static void threadwait(char *, pthread_t, bool *, char *, bool);

static int debug = false;
static int split = false;
static int verbose = false;

/* externals declared here */
char    database[PATH_MAX];							/* database file name */
char   *pidfile;									/* sentinal pid */
char   *sections[MAXSECT];							/* section names */
ini_t  *inidata;									/* loaded ini data */
bool    dryrun = false;								/* dry run flag */
pthread_mutex_t dblock;								/* sqlite lock */
sqlite3 *db;										/* db handle */
struct thread_info tinfo[MAXSECT];					/* our threads */
struct utsname utsbuf;								/* for host info */

static struct option long_options[] = {
	{ "ini-file", required_argument, NULL, 'f' },
	{ "debug", no_argument, &debug, 'd' },
	{ "dry-run", no_argument, NULL, 'D' },
	{ "split", no_argument, &split, 's' },
	{ "verbose", no_argument, &verbose, 'v' },
	{ "version", no_argument, NULL, 'V' },
	{ "help", no_argument, NULL, 'h' },
	{ 0, 0, 0, 0 }
};

int     readini(char *, char *);
void    activethreads(struct thread_info *);
void    debug_global(ini_t *, char *);
void    debug_section(ini_t *, char *);
void    debug_split(struct thread_info *, ini_t *);
void    debug_verbose(struct thread_info *);

int main(int argc, char *argv[])
{
	char    inifile[PATH_MAX];						/* ini file name */
	char   *myname;
	int     c;
	int     dbflags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
	int     i;
	int     index = 0;
	int     nsect;									/* number of sections found */
	struct thread_info dbinfo = { .ti_section = "global" };
	struct thread_info *ti;							/* thread settings */

	myname = base(argv[0]);
	umask(umask(0) | 022);							/* don't set less restrictive */
	*inifile = '\0';

	while(1) {
		c = getopt_long(argc, argv, "DdsVvf:h?", long_options, &index);

		if(c == -1)									/* end of options */
			break;

		switch (c) {

		case 'D':									/* dry run mode */
			dryrun = true;
			break;

		case 'd':									/* debug INI */
			debug = true;
			break;

		case 's':									/* debug INI and split */
			split = true;
			break;

		case 'V':									/* print version */
			fprintf(stdout, "%s: version %s\n", myname, VERSION_STRING);
			exit(EXIT_SUCCESS);

		case 'v':									/* verbose debug */
			verbose = true;
			break;

		case 'f':									/* INI file name */
			fullpath("/opt/sentinal/etc", optarg, inifile);
			break;

		case 'h':									/* print usage */
			help(myname);
			exit(EXIT_SUCCESS);

		case '?':									/* unknown option or -? */
			help(myname);
			exit(strcmp(argv[optind - 1], "-?") == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
		}
	}

	if(IS_NULL(inifile)) {
		help(myname);
		exit(EXIT_FAILURE);
	}

	/* convert long_options flags to bool */

	debug = debug ? true : false;
	split = split ? true : false;
	verbose = verbose ? true : false;

	/* check the INI file for unsafe permissions */

	if((nsect = readini(myname, inifile)) <= 0) {
		/* nothing to do or too many sections */
		SLOWEXIT(EXIT_FAILURE);
	}

	if(tablecollision(nsect))						/* sections would share tables */
		SLOWEXIT(EXIT_FAILURE);

	if(debug || split || verbose) {
		/* in order of precedence */

		debug_global(inidata, inifile);

		if(split) {
			for(i = 0; i < nsect; i++) {
				ti = &tinfo[i];
				debug_split(ti, inidata);
			}
		} else if(debug) {
			for(i = 0; i < nsect; i++)
				debug_section(inidata, sections[i]);
		} else if(verbose) {
			for(i = 0; i < nsect; i++) {
				ti = &tinfo[i];
				debug_verbose(ti);
				activethreads(ti);
			}
		}

		exit(EXIT_SUCCESS);
	}

	/* create pid file, check for lock */

	if(dryrun == false) {
		if(create_pid_file(pidfile) == false) {
			fprintf(stderr, "%s: can't create pidfile or pidfile is in use\n", myname);
			exit(EXIT_FAILURE);
		}
	} else {
		strlcpy(database, SQLMEMDB, PATH_MAX);
	}

	parentsignals();								/* important: signal handling */
	rlimit(MAXFILES);								/* limit the number of open files */

	/* version banner */

	fprintf(stderr, "%s: version %s %s %s\n", myname,
			VERSION_STRING, inifile, dryrun ? "(DRY RUN)" : "");

	/* remove and (re)create the database -- no point in keeping the old one */

	if(strcmp(database, SQLMEMDB) != 0)
		remove(database);

	if(sqlite3_open_v2(database, &db, dbflags, NULL) != SQLITE_OK) {
		fprintf(stderr, "%s: sqlite3_open_v2 failed\n", myname);
		exit(EXIT_FAILURE);
	}

	if(strcmp(database, SQLMEMDB) != 0)
		chmod(database, 0600);

	/* Configure the shared connection once, before any worker starts. */
	if(!journal_mode(&dbinfo, db) || !sync_commit(&dbinfo, db)) {
		sqlite3_close(db);
		exit(EXIT_FAILURE);
	}

	/* initialize thread locks */

	pthread_mutex_init(&dblock, NULL);

	/*
	 * start threads
	 * give them time to start and print their journal entries
	 */

	for(i = 0; i < nsect; i++) {
		ti = &tinfo[i];								/* shorthand */

		if(threadtype(ti, _DFS_THR)) {				/* filesystem free space */
			if(!ti->ti_retmin)
				fprintf(stderr,
						"%s: notice: recommend setting retmin in dfs threads\n",
						ti->ti_section);

			usleep((useconds_t) 400000);

			struct thread_info *thr = threadcopy(ti, _DFS_THR);

			if(thr == NULL || !init_thread_database(thr)) {
				fprintf(stderr, "%s: can't initialize %s database\n",
						ti->ti_section, _DFS_THR);
				exit(EXIT_FAILURE);
			}

			fprintf(stderr, "%s: start %s thread: %s\n", ti->ti_section, _DFS_THR,
					ti->ti_dirname);

			ti->dfs_active = pthread_create(&ti->dfs_tid, NULL, &dfsthread, thr) == 0;
		}

		if(threadtype(ti, _EXP_THR)) {				/* file expiration, retention, dirlimit */
			if(ti->ti_expiresiz && !ti->ti_expire)
				fprintf(stderr,
						"%s: warning: expire size = %s, expire time = 0 (off) -- this is a noop\n",
						ti->ti_section, ti->ti_expirestr);

			if(ti->ti_retmax && ti->ti_retmax < ti->ti_retmin) {
				fprintf(stderr,
						"%s: warning: retmax is less than retmin -- setting retmax = 0\n",
						ti->ti_section);

				ti->ti_retmax = 0;					/* don't lose anything */
			}

			usleep((useconds_t) 400000);

			struct thread_info *thr = threadcopy(ti, _EXP_THR);

			if(thr == NULL || !init_thread_database(thr)) {
				fprintf(stderr, "%s: can't initialize %s database\n",
						ti->ti_section, _EXP_THR);
				exit(EXIT_FAILURE);
			}

			fprintf(stderr, "%s: start %s thread: %s\n", ti->ti_section, _EXP_THR,
					ti->ti_dirname);

			ti->exp_active = pthread_create(&ti->exp_tid, NULL, &expthread, thr) == 0;
		}

		if(threadtype(ti, _SLM_THR)) {				/* simple log monitor */
			usleep((useconds_t) 400000);

			struct thread_info *thr = threadcopy(ti, _SLM_THR);

			if(thr == NULL) {
				fprintf(stderr, "%s: can't initialize %s thread\n",
						ti->ti_section, _SLM_THR);
				exit(EXIT_FAILURE);
			}

			fprintf(stderr, "%s: start %s thread: %s\n", ti->ti_section, _SLM_THR,
					ti->ti_dirname);

			ti->slm_active = pthread_create(&ti->slm_tid, NULL, &slmthread, thr) == 0;
		}

		if(threadtype(ti, _WRK_THR) && dryrun) {	/* would run command, create logs */
			fprintf(stderr, "%s: dry run: not starting %s thread\n", ti->ti_section,
					_WRK_THR);
		} else if(threadtype(ti, _WRK_THR)) {		/* worker (log ingestion) thread */
			usleep((useconds_t) 400000);

			struct thread_info *thr = threadcopy(ti, _WRK_THR);

			if(thr == NULL) {
				fprintf(stderr, "%s: can't initialize %s thread\n",
						ti->ti_section, _WRK_THR);
				exit(EXIT_FAILURE);
			}

			fprintf(stderr, "%s: start %s thread: %s\n", ti->ti_section, _WRK_THR,
					ti->ti_dirname);

			ti->wrk_active = pthread_create(&ti->wrk_tid, NULL, &workthread, thr) == 0;
		}
	}

	/* wait for threads that ended early */

	sleep(1);

	for(i = 0; i < nsect; i++) {
		ti = &tinfo[i];								/* shorthand */
		threadwait(ti->ti_section, ti->dfs_tid, &ti->dfs_active, _DFS_THR, false);
		threadwait(ti->ti_section, ti->exp_tid, &ti->exp_active, _EXP_THR, false);
		threadwait(ti->ti_section, ti->slm_tid, &ti->slm_active, _SLM_THR, false);
		threadwait(ti->ti_section, ti->wrk_tid, &ti->wrk_active, _WRK_THR, false);
	}

	/* wait for threads */

	for(i = 0; i < nsect; i++) {
		ti = &tinfo[i];								/* shorthand */
		threadwait(ti->ti_section, ti->dfs_tid, &ti->dfs_active, _DFS_THR, true);
		threadwait(ti->ti_section, ti->exp_tid, &ti->exp_active, _EXP_THR, true);
		threadwait(ti->ti_section, ti->slm_tid, &ti->slm_active, _SLM_THR, true);
		threadwait(ti->ti_section, ti->wrk_tid, &ti->wrk_active, _WRK_THR, true);
	}

	exit(EXIT_SUCCESS);
}

static bool create_pid_file(char *pidfile)
{
	int     fd;
	FILE   *fp;
	static FILE *pidfp;

	if(pidfp != NULL)
		return (false);

	if((fd = open(pidfile, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0640)) != -1) {
		if(lockf(fd, F_TLOCK, (off_t) 0) == -1) {	/* non-blocking: already running */
			close(fd);
			return (false);
		}

		ftruncate(fd, (off_t) 0);

		if((fp = fdopen(fd, "w")) == NULL) {
			close(fd);
			return (false);
		}

		fprintf(fp, "%d\n", getpid());
		fflush(fp);
		pidfp = fp;
		return (true);
	}

	return (false);
}

static bool init_thread_database(struct thread_info *ti)
{
	/* earlier threads may be mid-transaction */

	bool    rc;

	pthread_mutex_lock(&dblock);
	rc = create_table(ti, db) && create_index(ti, db);
	pthread_mutex_unlock(&dblock);

	return (rc);
}

static bool tablecollision(int nsect)
{
	/*
	 * dfs and exp tables are named from the truncated thread name, so
	 * sections that share it would drop and rebuild each other's tables;
	 * SQLite table names ignore case
	 */

	char   *tnames[] = { _DFS_THR, _EXP_THR };
	char    a[TASK_COMM_LEN];
	char    b[TASK_COMM_LEN];
	bool    found = false;
	int     i;
	int     j;
	size_t  t;

	for(t = 0; t < sizeof(tnames) / sizeof(tnames[0]); t++)
		for(i = 0; i < nsect; i++) {
			if(!threadtype(&tinfo[i], tnames[t]))
				continue;

			taskname(a, tinfo[i].ti_section, tnames[t]);

			for(j = i + 1; j < nsect; j++) {
				if(!threadtype(&tinfo[j], tnames[t]))
					continue;

				taskname(b, tinfo[j].ti_section, tnames[t]);

				if(strcasecmp(a, b) == 0) {
					fprintf(stderr,
							"error: sections [%s] and [%s] would share SQLite table %s; rename one\n",
							tinfo[i].ti_section, tinfo[j].ti_section, a);
					found = true;
				}
			}
		}

	return (found);
}

static struct thread_info *threadcopy(struct thread_info *ti, char *tname)
{
	struct thread_info *copy;

	copy = malloc(sizeof(struct thread_info));
	if(copy == NULL)
		return (NULL);

	*copy = *ti;
	copy->ti_task = NULL;
	copy->ti_sig = 0;

	if(threadname(copy, tname) == NULL) {
		free(copy);
		return (NULL);
	}

	return (copy);
}

static void threadwait(char *section, pthread_t tid,
					   bool *active, char *tname, bool block)
{
	int     ret;

	if(*active == false)
		return;

	ret = block ? pthread_join(tid, NULL) : pthread_tryjoin_np(tid, NULL);

	if(ret == 0) {
		fprintf(stderr, "%s: end %s thread\n", section, tname);
		*active = false;
	}
}

static void help(char *prog)
{
	fprintf(stderr, "Usage: %s -f ini-file [-dsDvV]\n", base(prog));
	fprintf(stderr,
			" -f, --ini-file   INI file, full path or relative to /opt/sentinal/etc\n");
	fprintf(stderr, " -d, --debug      print the INI file, exit\n");
	fprintf(stderr, " -s, --split      print the INI file with split sections, exit\n");
	fprintf(stderr, " -D, --dry-run    don't remove anything\n");
	fprintf(stderr, " -v, --verbose    print the INI file as interpreted, exit\n");
	fprintf(stderr, " -V, --version    print version number, exit\n");
	fprintf(stderr, " -?, --help       this message\n");
}

/* vim: set tabstop=4 shiftwidth=4 noexpandtab: */
