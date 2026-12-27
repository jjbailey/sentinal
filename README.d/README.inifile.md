# Description of INI files

INI files must contain a single Global section, and 1 to 32 Log sections.

## File Ownership and Permissions

The INI file dictates which commands sentinal runs and the uid/gid they run
as, so sentinal treats the file's owner as fully trusted and validates the
file before loading it. The INI file must:

- be a regular file (not a symlink, FIFO, device, etc.),
- be owned by `root` (uid 0) or by the user running sentinal, and
- have permissions no broader than `0644` (no group/other write,
  no execute or set-id bits).

Both sentinal and sentinalpipe refuse to start if any of these conditions
is not met. The recommended setup is `root`-owned, mode `0640` or `0644`:

    # chown root:root /opt/sentinal/etc/sentinal.ini
    # chmod 0644 /opt/sentinal/etc/sentinal.ini

## Global Section Keys

    pidfile:   process id file, absolute path, required
    database:  name of the sqlite3 database, optional, :memory: or path
               default :memory:

At normal startup, sentinal removes and recreates a configured database file.
It is temporary scan state, not persistent history; use a dedicated path whose
contents can be discarded.

## Section Keys

    command:   command line to run
               absolute path, optional, working directory is `dirname`

    dirlimit:  total size limit for matching files under dirname; size units
               as described in README.md; 0 = unlimited (off)
               default unlimited

    dirname:   thread and `postcmd` working directory, file location
               absolute path, required

    diskfree:  percent blocks free for unprivileged users; 0 = no monitor (off)
               default off

    expire:    file retention and minimum empty-directory age for rmdir,
               based on modification time; units = m, H, D, W, M, Y
               0 = no file expiration or directory age requirement (off)
               default unit = D
               default off

    expiresiz: exp thread: size threshold applied with expire; remove a file
               only when it is both older than expire and larger than this
               size; default 0/any size

    gid:       worker and `postcmd` groupname or gid; groupname
               root ok, gid 0 not ok; default nogroup when sentinal runs as root

    inofree:   percent inodes free for unprivileged users on the filesystem
               containing dirname; 0 = no monitor (off); default off

    pcrestr:   perl-compatible regex naming files to manage and,
               with rmdir, empty directories to remove; matches basenames only
               valid perl-compatible regex, required for dfs and exp threads

    pipename:  named pipe (FIFO) location
               absolute or relative path, required when `command` is defined

    postcmd:   command run for SLM size/HUP events or after a WRK log closes
               or rotates; %file = filename
               string passed to bash -c, optional, working directory is `dirname`
               used when `command` is defined (log ingestion) or
               `template` is defined (slm)
               unused when `command` and `template` are not defined
               default none

    retmax:    maximum number of logs to retain, regardless of
               expire time; 0 = no max (off)
               default off

    retmin:    minimum number of logs to retain, regardless of
               expire time; 0 = none (off)
               default off

    rmdir:     remove empty subdirectories whose basenames match pcrestr;
               true, false; honors expire when set, using directory mtime
               independent of expiresiz, retmin, and retmax
               default 0/false

    rotatesiz: wrk and slm threads: rotate size; size units as described in
               README.md; 0 = no rotate (off)
               default off (no rotate)

    subdirs:   option to search subdirectories; true, false
               default 1/true

    symlinks:  follow symlinks to files during scans; symlinked directories
               are not followed, and removing a matched symlink removes the
               link itself; true, false
               default 0/false

    template:  output file name, date(1) sequences %F %Y %m %d %H %M %S %s;
               relative to dirname; required for wrk and slm threads

    terse:     file removal notification; true = quiet, false =
               record file/directory removal
               default 0/false

    truncate:  truncate slm-managed files; true, false
               default 0/false

    uid:       worker and `postcmd` username or uid; username
               root ok, uid 0 not ok; default nobody when sentinal runs as root

The `TEMPLATE` and `PCRESTR` environment variables contain the values of the
`template` and `pcrestr` keys for `command` and `postcmd`.

When sentinal runs as a non-root user, `uid` and `gid` settings are ignored;
`command` and `postcmd` run as the sentinal process user.

## Token Expansions

The `template` key can contain tokens similar to the date command:

    %F:  %Y-%m-%d
    %Y:  year
    %m:  month
    %d:  day
    %H:  hour
    %M:  minute
    %S:  second
    %s:  seconds since epoch

The `postcmd` key can contain the current directory, file, hostname, and section:

    %path:  current dirname (path)
    %file:  current filename
    %host:  system hostname (nodename)
    %sect:  section name

## Threads

Thread names have a kernel-imposed length limit of 16 characters (15 + nul).
Thread names are assigned `<sectionname>_<taskname>`. Task names and purposes:

    dfs:  filesystem free space monitor thread
    exp:  file expire monitor thread
    slm:  simple log monitor thread
    wrk:  worker (log ingestion) thread

Example: file expire thread name for the section called `console`: `console_exp`

## Debugging INI Files

sentinal accepts three options for debugging.
`-d|--debug` print the INI file
`-s|--split` print the INI file with split sections
`-v|--verbose` prints INI files as interpreted and the threads that will run.

    $ /opt/sentinal/bin/sentinal -f /opt/sentinal/etc/example2.ini -d

    [example2]
    command   = /usr/bin/zstd -T4
    dirname   = /opt/sentinal/tests
    diskfree  = 85
    gid       = sentinal
    pcrestr   = example2-
    pipename  = example2.fifo
    retmax    = 25
    retmin    = 3
    rotatesiz = 1G
    subdirs   = true
    template  = example2-%Y-%m-%d_%H-%M-%S.log.zst
    uid       = sentinal

    $ /opt/sentinal/bin/sentinal -f /opt/sentinal/etc/example2.ini -s

    [example2]
    # dfs thread
    dirname   = /opt/sentinal/tests
    diskfree  = 85
    pcrestr   = example2-
    retmin    = 3
    subdirs   = true

    [example2]
    # exp thread
    dirname   = /opt/sentinal/tests
    pcrestr   = example2-
    retmax    = 25
    retmin    = 3
    subdirs   = true

    [example2]
    # wrk thread
    dirname   = /opt/sentinal/tests
    uid       = sentinal
    gid       = sentinal
    command   = /usr/bin/zstd -T4
    pipename  = example2.fifo
    rotatesiz = 1G
    template  = example2-%Y-%m-%d_%H-%M-%S.log.zst

    $ /opt/sentinal/bin/sentinal -f /opt/sentinal/etc/example2.ini -v

    [example2]
    command   = /usr/bin/zstd -T4
    #           zstd -f -T4 > /opt/sentinal/tests/example2-2024-05-26_11-20-20.log.zst
    dirname   = /opt/sentinal/tests
    subdirs   = 1
    pipename  = /opt/sentinal/tests/example2.fifo
    template  = example2-%Y-%m-%d_%H-%M-%S.log.zst
    #           example2-2024-05-26_11-20-20.log.zst
    pcrestr   = example2-
    uid       = 59
    gid       = 100
    rotatesiz = 1G
    diskfree  = 85.00
    expire    = 0m
    retmin    = 3
    retmax    = 25
    # threads   dfs: true   exp: true   slm: false   wrk: true

## Key Usage

The following table lists the possible INI file keys and the threads
in which they can be used.

|    Key    |   Pertains to   |
| :-------: | :-------------: |
|  command  |       wrk       |
| dirlimit  |       exp       |
|  dirname  | dfs exp slm wrk |
| diskfree  |       dfs       |
|  expire   |       exp       |
| expiresiz |       exp       |
|    gid    |     slm wrk     |
|  inofree  |       dfs       |
|  pcrestr  |   dfs exp wrk   |
| pipename  |       wrk       |
|  postcmd  |     slm wrk     |
|  retmax   |       exp       |
|  retmin   |     dfs exp     |
|   rmdir   |     dfs exp     |
| rotatesiz |     slm wrk     |
|  subdirs  |     dfs exp     |
| symlinks  |     dfs exp     |
| template  |     slm wrk     |
|   terse   |     dfs exp     |
| truncate  |       slm       |
|    uid    |     slm wrk     |
