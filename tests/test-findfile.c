/* Check scan results with directory type hints and with DT_UNKNOWN fallback. */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include "sentinal.h"

bool dryrun = true;
static bool unknown_types;

struct dirent *__real_readdir(DIR *);

struct dirent *__wrap_readdir(DIR *dirp)
{
	struct dirent *entry = __real_readdir(dirp);

#ifdef _DIRENT_HAVE_D_TYPE
	if(entry && unknown_types)
		entry->d_type = DT_UNKNOWN;
#endif
	return (entry);
}

#define CHECK(expr) do { \
	if(!(expr)) { \
		fprintf(stderr, "line %d: %s\n", __LINE__, #expr); \
		return (EXIT_FAILURE); \
	} \
} while(0)

static int scalar(sqlite3 *db, const char *sql)
{
	sqlite3_stmt *stmt = NULL;
	int value = -1;

	if(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK &&
	   sqlite3_step(stmt) == SQLITE_ROW)
		value = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);
	return (value);
}

int main(int argc, char **argv)
{
	sqlite3 *db = NULL;
	struct thread_info ti = {0};
	uint32_t nextid;

	CHECK(argc == 3);
	unknown_types = atoi(argv[2]) != 0;
	ti.ti_section = ti.ti_task = "scan";
	ti.ti_dirname = argv[1];
	ti.ti_pcrestr = "^match";
	CHECK(pcrecompile(&ti));
	CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
	CHECK(journal_mode(&ti, db) && sync_commit(&ti, db));

	for(int links = 0; links < 2; links++) {
		for(int subdirs = 0; subdirs < 2; subdirs++) {
			for(int rmdir = 0; rmdir < 2; rmdir++) {
				ti.ti_symlinks = links;
				ti.ti_subdirs = subdirs;
				ti.ti_rmdir = rmdir;
				nextid = 1;
				CHECK(findfile(&ti, true, &nextid, ti.ti_dirname, db) == 8);
				CHECK(count_files(&ti, db) == 1 + links + subdirs);
				CHECK(scalar(db, "SELECT COUNT(*) FROM scan_dir") == (subdirs ? 4 : 1));
				CHECK(scalar(db, "SELECT COUNT(*) FROM scan_dir WHERE db_empty = 1") ==
					  (subdirs && rmdir ? 1 : 0));
				CHECK(scalar(db, "SELECT COUNT(*) FROM scan_file WHERE db_file = 'match-outside'") == 0);
			}
		}
	}

	CHECK(sqlite3_close(db) == SQLITE_OK);
	pcre2_code_free(ti.ti_pcrecmp);
	return (EXIT_SUCCESS);
}
