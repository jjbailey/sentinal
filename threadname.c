/*
 * threadname.c
 * Name the thread for use with shell utils.
 *
 * Copyright (c) 2021-2026 jjb
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found
 * in the root directory of this source tree.
 */

#include <stdio.h>
#include <ctype.h>
#include "sentinal.h"

void taskname(char *task, const char *section, const char *tname)
{
	/*
	 * strict format: <section name>_<thread name> in a TASK_COMM_LEN buffer
	 * also the SQLite table name prefix for dfs and exp threads
	 */

	char    delbuf[BUFSIZ];							/* delete string */
	char   *p;
	char    secbuf[BUFSIZ];							/* for copy of section */
	size_t  strdel(char *, const char *, char *, size_t);

	/* remove the thread_type if it's already in the name */
	snprintf(delbuf, BUFSIZ, "_%s", tname);
	strdel(secbuf, section, delbuf, BUFSIZ);

	/* add tname to the section name and call it the task name */
	snprintf(task, TASK_COMM_LEN, "%.11s_%.3s", secbuf, tname);

	for(p = task; *p; p++)
		if(!isalnum((unsigned char)*p) && *p != '_')
			*p = '_';
}

char   *threadname(struct thread_info *ti, char *tname)
{
	if((ti->ti_task = (char *)malloc(TASK_COMM_LEN)) == NULL)
		return (NULL);

	taskname(ti->ti_task, ti->ti_section, tname);
	return (ti->ti_task);
}

/* vim: set tabstop=4 shiftwidth=4 noexpandtab: */
