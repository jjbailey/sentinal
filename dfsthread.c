/*
 * dfsthread.c
 * Filesystem monitor thread.  Remove files to create the desired free space.
 *
 * Copyright (c) 2021-2026 jjb
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found
 * in the root directory of this source tree.
 */

#define	_GNU_SOURCE

#include <stdio.h>
#include <sys/types.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sqlite3.h>
#include <string.h>
#include <unistd.h>
#include "sentinal.h"

#define	SCANRATE        (ONE_MINUTE)
#define	DRYSCAN         30							/* scanrate for dryrun */

static inline bool LOW_RES(float target, float avail)
{
	return target > 0 && avail < target;
}

/* subtract from avail for extra space, reduce flapping */
#define	PADDING			0.295f

static bool getvfsstats(struct thread_info *, float *, float *);
static bool process_files(struct thread_info *, sqlite3 *);
static void resource_report(struct thread_info *, bool, float, float);

static char *sql_selectfiles = "SELECT db_dir, db_file\n \
    FROM  \"%s_dir\", \"%s_file\"\n \
    WHERE db_dirid = db_id\n \
    ORDER BY db_time\n \
    LIMIT %d;";

/* externals */
extern pthread_mutex_t dblock;						/* sqlite lock */

void   *dfsthread(void *arg)
{
	bool    firstrun = true;						/* initial status report */
	bool    lowres = false;							/* low resources flag */
	bool    prev_lowres = false;					/* from prior loop */
	bool    recovered = false;						/* previous run was low */
	bool    runreport = true;						/* for resource_report */
	extern sqlite3 *db;								/* db handle */
	float   pc_bfree = 0;							/* blocks free */
	float   pc_ffree = 0;							/* files free */
	float   save_pc_bfree = 0;						/* saved blocks free */
	float   save_pc_ffree = 0;						/* saved files free */
	struct statvfs svbuf;							/* filesystem status */
	struct thread_info *ti = arg;					/* thread settings */
	uint32_t nextid = 1;							/* db_id, db_dirid */
	uint32_t seed;									/* random seed */

	/*
	 * this thread requires:
	 *  - ti_pcrecmp
	 *  - at least one of:
	 *    - ti_diskfree
	 *    - ti_inofree
	 *
	 * optional:
	 *  - ti_retmin
	 *
	 * find options:
	 *  - ti_subdirs
	 *  - ti_symlinks
	 */

	if(ti->ti_task == NULL && threadname(ti, _DFS_THR) == NULL)
		return ((void *)0);

	pthread_setname_np(pthread_self(), ti->ti_task);

	if(findmnt(ti->ti_dirname, ti->ti_mountdir) == NULL) {	/* actual mountpoint */
		/* statvfs on any path reports its filesystem */
		fprintf(stderr, "%s: can't find mountpoint, using %s\n", ti->ti_section,
				ti->ti_dirname);
		strlcpy(ti->ti_mountdir, ti->ti_dirname, PATH_MAX);
	}
	memset(&svbuf, '\0', sizeof(svbuf));

	if(statvfs(ti->ti_mountdir, &svbuf) == -1) {
		fprintf(stderr, "%s: cannot stat: %s\n", ti->ti_section, ti->ti_mountdir);
		return ((void *)0);
	}

	if(ti->ti_diskfree > 0) {
		fprintf(stderr, "%s: monitor disk: %s for %.2f%% free\n",
				ti->ti_section, ti->ti_mountdir, ti->ti_diskfree);

		if(svbuf.f_blocks == 0) {
			/* test for zero blocks reported */
			fprintf(stderr, "%s: no block support: %s\n", ti->ti_section,
					ti->ti_mountdir);
			ti->ti_diskfree = 0;
		}
	}

	if(ti->ti_inofree > 0) {
		fprintf(stderr, "%s: monitor inode: %s for %.2f%% free\n",
				ti->ti_section, ti->ti_mountdir, ti->ti_inofree);

		if(svbuf.f_files == 0) {
			/* test for zero inodes reported (e.g. AWS EFS) */
			fprintf(stderr, "%s: no inode support: %s\n", ti->ti_section,
					ti->ti_mountdir);
			ti->ti_inofree = 0;
		}
	}

	if(ti->ti_diskfree == 0 && ti->ti_inofree == 0) {
		/* nothing to do here */
		return ((void *)0);
	}

	if(ti->ti_retmin)
		fprintf(stderr, "%s: monitor file: %s for retmin %u\n",
				ti->ti_section, ti->ti_pcrestr, ti->ti_retmin);

	/* monitor filesystem usage */
	/* let's not start all the same thread types at once */

	seed = (unsigned int)(time(NULL) ^ (uintptr_t) pthread_self());
	usleep(rand_r(&seed) & 0xFFFFF);

	for(;;) {
		if(getvfsstats(ti, &pc_bfree, &pc_ffree) == false)
			return ((void *)0);

		/* report low resources */

		lowres = LOW_RES(ti->ti_diskfree, pc_bfree) || LOW_RES(ti->ti_inofree, pc_ffree);

		recovered = prev_lowres && !lowres;			/* report low -> healthy */

		/* report changes >= 1% from last status report */

		runreport = (fabsf(pc_bfree - save_pc_bfree) >= 1.0f ||
					 fabsf(pc_ffree - save_pc_ffree) >= 1.0f);

		if(firstrun || lowres || runreport || recovered) {
			resource_report(ti, lowres, pc_bfree, pc_ffree);
			firstrun = false;
			runreport = false;
			save_pc_bfree = pc_bfree;
			save_pc_ffree = pc_ffree;
		}

		prev_lowres = lowres;

		if(lowres) {
			bool    throttle = true;				/* nothing removed, back off */

			/*
			 * for multiple threads monitoring the same filesystem
			 * give the other thread(s) a chance to run first
			 */

			usleep(rand_r(&seed) & 0xFFFFF);

			pthread_mutex_lock(&dblock);

			if(findfile(ti, true, &nextid, ti->ti_dirname, db) > 0) {
				/* process directories emptied by previous run */

				if(ti->ti_rmdir)
					process_dirs(ti, db);

				/* process matching files */

				throttle = process_files(ti, db);
				runreport = true;
			}

			pthread_mutex_unlock(&dblock);

			/*
			 * sleep outside the lock: dblock is shared by every
			 * section's dfs/exp thread, so holding it across this
			 * delay would stall unrelated, healthy filesystems for
			 * as long as this one stays low on space
			 */

			if(throttle)
				sleep(SCANRATE);

			continue;
		}

		sleep(dryrun ? DRYSCAN : SCANRATE);
	}

	/* notreached */
	return ((void *)0);
}

static void resource_report(struct thread_info *ti, bool lowres, float blk, float ino)
{
	if(lowres == false) {							/* initial/recovery/status report */
		if(ti->ti_diskfree > 0)
			fprintf(stderr, "%s: %s: %.2f%% blocks free\n",
					ti->ti_section, ti->ti_dirname, blk);

		if(ti->ti_inofree > 0)
			fprintf(stderr, "%s: %s: %.2f%% inodes free\n",
					ti->ti_section, ti->ti_dirname, ino);
	} else {										/* low resource report */
		if(LOW_RES(ti->ti_diskfree, blk))
			fprintf(stderr, "%s: low free blocks %s: %.2f%% <= %.2f%%\n",
					ti->ti_section, ti->ti_dirname, blk, ti->ti_diskfree);

		if(LOW_RES(ti->ti_inofree, ino))
			fprintf(stderr, "%s: low free inodes %s: %.2f%% <= %.2f%%\n",
					ti->ti_section, ti->ti_dirname, ino, ti->ti_inofree);
	}

	fflush(stderr);
}

static bool process_files(struct thread_info *ti, sqlite3 *db)
{
	char   *db_dir;									/* sql data */
	char   *db_file;								/* sql data */
	char    filename[PATH_MAX];						/* full pathname */
	char    stmt[BUFSIZ];							/* statement buffer */
	float   pc_bfree = 0;							/* blocks free */
	float   pc_ffree = 0;							/* files free */
	int     dfd;									/* dirname fd */
	int     drcount = 0;							/* dry run count */
	int     namelen;								/* assembled pathname length */
	sqlite3_stmt *pstmt = NULL;						/* prepared statement */
	uint32_t filecount;								/* matching files */
	uint32_t removed = 0;							/* matching files removed */
	bool    throttle = false;						/* caller should sleep before retry */

	/* count all files */

	if((filecount = count_files(ti, db)) < 1)
		return (true);

	/* process all files */

	if(snprintf(stmt, BUFSIZ, sql_selectfiles,
				ti->ti_task, ti->ti_task, QUERYLIM) >= BUFSIZ) {
		fprintf(stderr, "%s: SQL statement truncated\n", ti->ti_section);
		return (true);
	}

	if(sqlite3_prepare_v2(db, stmt, -1, &pstmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "%s: sqlite3_prepare_v2: %s\n", ti->ti_section,
				sqlite3_errmsg(db));

		return (true);
	}

	for(;;) {
		/* check if usage dropped before we got here */

		if(getvfsstats(ti, &pc_bfree, &pc_ffree) == false)
			break;

		/*
		 * subtract padding from available space to
		 * provide a bit more space than the configured value
		 */

		if(!LOW_RES(ti->ti_diskfree, pc_bfree - PADDING) &&
		   !LOW_RES(ti->ti_inofree, pc_ffree - PADDING))
			break;

		if(ti->ti_retmin && ti->ti_retmin >= filecount) {
			fprintf(stderr, "%s: cannot clear space: retmin >= filecount: %u >= %u\n",
					ti->ti_section, ti->ti_retmin, filecount);

			throttle = true;
			break;
		}

		if(dryrun && drcount++ == 10) {				/* dryrun doesn't remove anything */
			if(!ti->ti_terse)
				fprintf(stderr, "%s: ...\n", ti->ti_section);

			break;
		}

		if(sqlite3_step(pstmt) != SQLITE_ROW)
			break;

		db_dir = (char *)sqlite3_column_text(pstmt, 0);
		db_file = (char *)sqlite3_column_text(pstmt, 1);

		if(IS_NULL(db_file)) {
			fprintf(stderr, "%s: null file entry in database\n", ti->ti_section);
			continue;
		}

		if(NOT_NULL(db_dir))
			namelen = snprintf(filename, PATH_MAX, "%s/%s/%s",
							   ti->ti_dirname, db_dir, db_file);
		else
			namelen = snprintf(filename, PATH_MAX, "%s/%s", ti->ti_dirname, db_file);

		if(namelen >= PATH_MAX) {					/* truncated name is wrong name */
			fprintf(stderr, "%s: pathname truncated\n", ti->ti_section);
			continue;
		}

		if(rmfile(ti, filename, "remove")) {
			removed++;
			filecount--;
		}
	}

	sqlite3_finalize(pstmt);

	/* modified buffer cache pages */

	if((dfd = open(ti->ti_dirname, O_RDONLY)) >= 0) {
		fdatasync(dfd);
		close(dfd);
	}

	if(removed > 0)
		fprintf(stderr, "%s: %u %s removed\n", ti->ti_section,
				removed, removed == 1 ? "file" : "files");

	return (throttle || removed == 0);
}

static inline double percent(double x, double y)
{
	return (y != 0.0) ? (x / y) * 100.0 : 0.0;
}

static bool getvfsstats(struct thread_info *ti, float *blk, float *ino)
{
	struct statvfs svbuf;							/* filesystem status */

	if(statvfs(ti->ti_mountdir, &svbuf) == -1) {
		fprintf(stderr, "%s: cannot stat: %s\n", ti->ti_section, ti->ti_mountdir);
		return (false);
	}

	if(ti->ti_diskfree > 0)
		*blk = (float)percent(svbuf.f_bavail, svbuf.f_blocks);

	if(ti->ti_inofree > 0)
		*ino = (float)percent(svbuf.f_favail, svbuf.f_files);

	return (true);
}

/* vim: set tabstop=4 shiftwidth=4 noexpandtab: */
