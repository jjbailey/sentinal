/*
 * workthread.c
 * Execute command, read input from a FIFO, write output to a logfile.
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
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#include "sentinal.h"
#include "basename.h"

#define PIPEBUFSIZ  (4 << 20)						/* 4MiB, better size for IPC i/o */

#define	ROTATE(lim,n,sig)	((lim && n > lim) || sig == SIGHUP)
#define	STAT(file,buf)		(stat(file, &buf) == -1 ? -1 : buf.st_size)

static int fifoopen(struct thread_info *);
static void fifosize(int, int);
static bool pipewrite(struct thread_info *, char *, ssize_t);

void   *workthread(void *arg)
{
	char    filename[PATH_MAX];						/* full pathname */
	char   *pipebuf;								/* pipe read buffer, heap-allocated:
													   too large for a thread stack */
	char   *zargv[MAXARGS];							/* arglist for fifo reader */
	int     holdfd = 0;								/* fd to hold FIFO open */
	int     i;
	int     logfd;									/* primary FIFO fd */
	int     pipefd[2];								/* pipe readers and writers */
	int     status;									/* child status codes */
	ssize_t n;										/* FIFO read */
	sig_atomic_t sig_seen = 0;						/* parent signal generation */
	struct dropinfo di;								/* prepared privilege drop */
	struct stat stbuf;								/* file status */
	struct thread_info *ti = arg;					/* thread settings */

	/*
	 * this thread requires:
	 *  - ti_command
	 *  - ti_pipename
	 *  - ti_template
	 *
	 * optional, recommended:
	 *  - ti_rotatesiz
	 *
	 * optional:
	 *  - ti_postcmd
	 *
	 * optional, likely required by use case:
	 *  - ti_uid
	 *  - ti_gid
	 */

	if(ti->ti_task == NULL && threadname(ti, _WRK_THR) == NULL)
		return ((void *)0);

	pthread_setname_np(pthread_self(), ti->ti_task);

	fprintf(stderr, "%s: command: %s\n", ti->ti_section, ti->ti_command);

	if(workcmd(ti->ti_argc, ti->ti_argv, zargv) == 0) {
		/* shouldn't happen */
		fprintf(stderr, "%s: no work\n", ti->ti_section);
		return ((void *)0);
	}

	if((pipebuf = malloc(PIPEBUFSIZ)) == NULL) {
		fprintf(stderr, "%s: can't allocate %d byte pipe buffer\n",
				ti->ti_section, PIPEBUFSIZ);
		return ((void *)0);
	}

	if(ti->ti_rotatesiz)
		fprintf(stderr, "%s: monitor file: %s for size %s\n",
				ti->ti_section, ti->ti_pcrestr, ti->ti_rotatestr);

	for(;;) {
		/* set up pipes */

		if((logfd = fifoopen(ti)) == -1) {
			sleep(ONE_MINUTE);
			continue;
		}

		if(pipe(pipefd) == -1) {
			fprintf(stderr, "%s: can't create IPC pipe\n", ti->ti_section);
			close(logfd);
			sleep(ONE_MINUTE);
			continue;
		}

		logname(ti->ti_template, ti->ti_filename);
		fullpath(ti->ti_dirname, ti->ti_filename, filename);

		/* for systemctl status sentinal */

		fprintf(stderr, "%s: ", ti->ti_section);
		for(i = 0; zargv[i]; i++)
			fprintf(stderr, "%s ", zargv[i]);
		fprintf(stderr, "> %s\n", filename);		/* show redirect */

		/* get going */

		if(!preparedrop(ti, &di)) {
			fprintf(stderr, "%s: can't look up uid %d\n", ti->ti_section, ti->ti_uid);
			close(logfd);
			close(pipefd[0]);
			close(pipefd[1]);
			sleep(ONE_MINUTE);
			continue;
		}

		switch (ti->ti_pid = fork()) {

		case -1:
			fprintf(stderr, "%s: can't fork command\n", ti->ti_section);
			close(logfd);
			close(pipefd[0]);
			close(pipefd[1]);
			sleep(ONE_MINUTE);
			continue;

		case 0:
			/*
			 * child: command reads from sentinal, writes to stdout
			 * application -> FIFO -> sentinal -> IPC pipe -> command -> logfile
			 */

			/* multithreaded parent: no stdio, _exit() only */

			if(droppriv(&di) == -1) {
				childerr(ti->ti_section, "can't drop privileges", NULL);
				CHILDEXIT(EXIT_FAILURE);
			}

			if(access(ti->ti_dirname, R_OK | W_OK | X_OK) == -1) {
				childerr(ti->ti_section, "insufficient permissions for", ti->ti_dirname);
				CHILDEXIT(EXIT_FAILURE);
			}

			if(chdir(ti->ti_dirname) == -1) {
				childerr(ti->ti_section, "can't cd to", ti->ti_dirname);
				CHILDEXIT(EXIT_FAILURE);
			}

			close(pipefd[1]);						/* close unused write end */
			dup2(pipefd[0], STDIN_FILENO);			/* new stdin */
			close(STDOUT_FILENO);

			/*
			 * O_NOFOLLOW: the directory is writable by the configured uid
			 * O_APPEND: a same-second rotation reuses the name; keep both
			 */

			if(open(filename, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0644) == -1) {
				/* shouldn't happen */

				childerr(ti->ti_section, "can't create", filename);
				CHILDEXIT(EXIT_FAILURE);
			} else {
				/* new stdout -- close parent's and unused fds */

				for(i = 3; i < MAXFILES; i++)
					close(i);

				/* execution environment */

				setenv("HOME", di.di_home, 1);
				setenv("PATH", PATH, 1);
				setenv("SHELL", BASH, 1);
				setenv("TEMPLATE", ti->ti_template, 1);
				setenv("PCRESTR", ti->ti_pcrestr, 1);

				umask(umask(0) | 022);				/* don't set less restrictive */
				nice(1);
				execv(ti->ti_path, zargv);
				childerr(ti->ti_section, "can't exec", ti->ti_path);
				_exit(EXIT_FAILURE);
			}

		default:
			/*
			 * parent: sentinal reads from FIFO, writes to stdout
			 * application -> FIFO -> sentinal -> IPC pipe -> command -> logfile
			 */

			close(pipefd[0]);						/* close unused read end */
			ti->ti_wfd = pipefd[1];					/* save fd for close */

			/* parent needs to keep the pipe open for reading */

			if(holdfd > 0)
				close(holdfd);

			holdfd = open(ti->ti_pipename, O_RDONLY | O_NONBLOCK);

			/* begin */

			ti->ti_sig = 0;							/* reset */

			for(;;) {
				if((n = read(logfd, pipebuf, PIPEBUFSIZ)) == -1 && errno == EINTR)
					continue;

				if(n == -1)
					fprintf(stderr, "%s: read %s: %s\n", ti->ti_section,
							base(ti->ti_pipename), strerror(errno));

				if(n <= 0)
					break;

				if(pipewrite(ti, pipebuf, n) == false)
					break;

				if((i = parentsigcheck(&sig_seen)) != 0)
					ti->ti_sig = i;

				if(ROTATE(ti->ti_rotatesiz, STAT(filename, stbuf), ti->ti_sig)) {
					/* ti_rotatesiz or signaled to logrotate */

					fprintf(stderr, "%s: rotate %s\n", ti->ti_section, ti->ti_filename);
					ti->ti_sig = 0;					/* reset */
					break;
				}
			}

			/* done */

			if(n == 0) {							/* writer is gone */
				close(holdfd);
				holdfd = 0;
			}

			close(ti->ti_wfd);

			while(waitpid(ti->ti_pid, &status, 0) == -1 && errno == EINTR)
				continue;

			ti->ti_wfd = EOF;						/* done with this file */

			/* if file is empty, write failed, e.g. */
			/* No space left on device (cannot write compressed block) */

			if(STAT(filename, stbuf) > 0) {			/* success */
				if(NOT_NULL(ti->ti_postcmd))
					if((status = postcmd(ti, filename)) != 0) {
						fprintf(stderr, "%s: postcmd exit: %d\n", ti->ti_section, status);
						sleep(5);					/* be nice */
					}
			} else {								/* fail */
				remove(filename);					/* exists, CWE-367 N/A */
				sleep(5);							/* be nice */
			}

			close(logfd);							/* pipe remains held open by holdfd */
		}
	}

	/* notreached */
	return ((void *)0);
}

static void fifosize(int fd, int size)
{
	/* max pipesize is in /proc/sys/fs/pipe-max-size */
	/* kernels 2.6.35 and newer */

#ifdef	F_SETPIPE_SZ								/* undefined in < 2.6.35 kernels */

	if(fcntl(fd, F_GETPIPE_SZ) != size)
		fcntl(fd, F_SETPIPE_SZ, size);

#endif												/* F_SETPIPE_SZ */
}

static bool pipewrite(struct thread_info *ti, char *buf, ssize_t len)
{
	ssize_t n;
	ssize_t off = 0;

	while(off < len) {
		n = write(ti->ti_wfd, buf + off, (size_t)(len - off));
		if(n == -1) {
			if(errno == EINTR)
				continue;

			fprintf(stderr, "%s: write failed %s: %s\n", ti->ti_section,
					ti->ti_filename, strerror(errno));
			return (false);
		}

		if(n == 0)
			return (false);

		off += n;
	}

	return (true);
}

#define	MKFIFO_NOPRIV	255							/* mkfifo child exit: droppriv failed */

static int fifoopen(struct thread_info *ti)
{
	int     fd;
	int     status;
	pid_t   pid;
	bool    pflag = false;
	struct stat stbuf;								/* file status */

	/* create a FIFO; lstat and O_NOFOLLOW below refuse symlinks */

	if(lstat(ti->ti_pipename, &stbuf) == 0) {		/* found something */
		if(!S_ISFIFO(stbuf.st_mode)) {
			fprintf(stderr, "%s: not a FIFO: %s\n", ti->ti_section,
					base(ti->ti_pipename));

			return (-1);
		}
	} else
		pflag = true;

	if(pflag) {										/* need a FIFO */
		struct dropinfo di;							/* prepared privilege drop */

		if(!preparedrop(ti, &di)) {
			fprintf(stderr, "%s: can't look up uid %d\n", ti->ti_section, ti->ti_uid);
			return (-1);
		}

		/* fork to set ids */

		if((pid = fork()) == -1) {
			fprintf(stderr, "%s: can't fork for mkfifo\n", ti->ti_section);
			return (-1);
		}

		if(pid == 0) {
			/* no stdio, _exit() only; mkfifo errno is the exit status */

			if(droppriv(&di) == -1) {
				childerr(ti->ti_section, "can't drop privileges", NULL);
				_exit(MKFIFO_NOPRIV);
			}

			if(mkfifo(ti->ti_pipename, 0600) == -1)
				_exit(errno > 0 && errno < MKFIFO_NOPRIV ? errno : EXIT_FAILURE);

			_exit(EXIT_SUCCESS);
		}

		if(pid > 0) {
			while(waitpid(pid, &status, 0) == -1)
				if(errno != EINTR) {
					fprintf(stderr, "%s: can't wait for mkfifo: %s\n", ti->ti_section,
							strerror(errno));

					return (-1);
				}

			if(!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
				if(WIFEXITED(status) && WEXITSTATUS(status) != MKFIFO_NOPRIV)
					fprintf(stderr, "%s: can't mkfifo %s: %s\n", ti->ti_section,
							base(ti->ti_pipename), strerror(WEXITSTATUS(status)));
				else
					fprintf(stderr, "%s: can't mkfifo %s\n", ti->ti_section,
							base(ti->ti_pipename));

				return (-1);
			}
		}
	}

	/* O_NOFOLLOW: refuse to follow a symlink swapped in for the FIFO */

	while((fd = open(ti->ti_pipename, O_RDONLY | O_NOFOLLOW)) == -1) {
		if(errno == EINTR)
			continue;

		fprintf(stderr, "%s: can't open %s: %s\n", ti->ti_section,
				base(ti->ti_pipename), strerror(errno));

		break;
	}

	if(fd != -1) {
		/*
		 * confirm we opened a FIFO (not a regular file swapped in after
		 * the lstat above), then reinforce ownership/mode on the open fd
		 * so a path race cannot redirect chown/chmod to another target
		 */

		if(fstat(fd, &stbuf) == -1 || !S_ISFIFO(stbuf.st_mode)) {
			fprintf(stderr, "%s: not a FIFO: %s\n", ti->ti_section,
					base(ti->ti_pipename));

			close(fd);
			return (-1);
		}

		fifosize(fd, FIFOSIZ);
		fchown(fd, ti->ti_uid, ti->ti_gid);
		fchmod(fd, 0600);
	}

	return (fd);
}

/* vim: set tabstop=4 shiftwidth=4 noexpandtab: */
