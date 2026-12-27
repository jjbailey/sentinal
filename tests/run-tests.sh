#!/bin/bash
# tests/run-tests.sh
# Smoke and regression tests for sentinal; run from the source directory
# after "make". Uses a temporary directory and needs no root privileges.

BIN=${BIN:-$PWD}
T=$(mktemp -d)
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$T"' EXIT
fail=0

check() {	# check description command...
	local desc=$1
	shift

	if "$@"; then
		echo "ok:   $desc"
	else
		echo "FAIL: $desc"
		fail=1
	fi
}

ini() {		# ini name body -- write a valid INI file, print its path
	local f=$T/$1.ini

	printf '[global]\npidfile = %s/%s.pid\ndatabase = :memory:\n\n%s\n' "$T" "$1" "$2" > "$f"
	chmod 644 "$f"
	echo "$f"
}

# version and option handling

check "-V prints the version" "$BIN/sentinal" -V
"$BIN/sentinal" --bogus >/dev/null 2>&1
check "unknown option exits non-zero" test $? -ne 0
"$BIN/sentinal" -? >/dev/null 2>&1
check "-? exits zero" test $? -eq 0

# thread selection (-v)

mkdir -p "$T/d"
f=$(ini thr "[exp]
dirname = $T/d
pcrestr = ^x
expire = 1D
retmin = 1")
"$BIN/sentinal" -f "$f" -v 2>&1 | grep -q 'dfs: false   exp: true   slm: false   wrk: false'
check "-v reports an exp thread" test ${PIPESTATUS[1]} -eq 0

f=$(ini nothr "[none]
dirname = $T/d
pcrestr = ^x")
"$BIN/sentinal" -f "$f" -v 2>&1 | grep -q 'dfs: false   exp: false   slm: false   wrk: false'
check "-v reports no threads without a trigger key" test ${PIPESTATUS[1]} -eq 0

# INI file permissions

f=$(ini perm "[exp]
dirname = $T/d
pcrestr = ^x
expire = 1D")
chmod 666 "$f"
"$BIN/sentinal" -f "$f" -v >/dev/null 2>&1
check "group/other-writable INI is refused" test $? -ne 0

# expiration removes old matching files and keeps the rest

mkdir -p "$T/exp"
touch -d '3 days ago' "$T/exp/old1" "$T/exp/old2" "$T/exp/other-old"
touch "$T/exp/new"
f=$(ini expire "[e]
dirname = $T/exp
pcrestr = ^old
expire = 1D")
timeout 5 "$BIN/sentinal" -f "$f" >/dev/null 2>&1
check "expire removed old matches" test ! -e "$T/exp/old1" -a ! -e "$T/exp/old2"
check "expire kept non-matching and recent files" test -e "$T/exp/other-old" -a -e "$T/exp/new"

# retmin protects files, dry run removes nothing

mkdir -p "$T/ret"
touch -d '3 days ago' "$T/ret/a1" "$T/ret/a2" "$T/ret/a3"
f=$(ini retmin "[r]
dirname = $T/ret
pcrestr = ^a
expire = 1D
retmin = 3")
timeout 5 "$BIN/sentinal" -f "$f" >/dev/null 2>&1
check "retmin keeps files that would expire" test -e "$T/ret/a1" -a -e "$T/ret/a2" -a -e "$T/ret/a3"

touch -d '3 days ago' "$T/exp/dryfile"
f=$(ini dry "[r]
dirname = $T/exp
pcrestr = ^dryfile
expire = 1D")
timeout 5 "$BIN/sentinal" -f "$f" -D >/dev/null 2>&1
check "dry run removes nothing" test -e "$T/exp/dryfile"

# slm: dry run and failed postcmd never truncate, an untouched file is
# post-processed once per rotatesiz of growth rather than on every write

slm() {		# slm name postcmd [truncate] -- slm INI for $T/slm/name.log
	ini "slm-$1" "[$1]
dirname = $T/slm
template = $1.log
postcmd = $2
rotatesiz = 1K
truncate = ${3:-true}"
}

grow() {	# grow file -- append to an slm log after the thread starts
	sleep 2
	for i in 1 2 3 4 5; do printf 'more\n' >> "$1"; sleep 0.3; done
}

mkdir -p "$T/slm"
head -c 2048 /dev/zero > "$T/slm/sdry.log"
f=$(slm sdry "/bin/echo hi")
grow "$T/slm/sdry.log" &
timeout 5 "$BIN/sentinal" -f "$f" -D >/dev/null 2>&1
wait
check "slm dry run does not truncate" test "$(stat -c %s "$T/slm/sdry.log")" -eq 2073

head -c 2048 /dev/zero > "$T/slm/sgrow.log"
f=$(slm sgrow /bin/true false)
grow "$T/slm/sgrow.log" &
timeout 5 "$BIN/sentinal" -f "$f" >"$T/slm-grow.log" 2>&1
wait
check "slm runs postcmd once while an untouched file grows by less than rotatesiz" \
	test "$(grep -c '^sgrow: /bin/true' "$T/slm-grow.log")" -eq 1

head -c 2048 /dev/zero > "$T/slm/sfail.log"
f=$(slm sfail /bin/false)
timeout 3 "$BIN/sentinal" -f "$f" >/dev/null 2>&1
check "slm keeps the log when postcmd fails" test "$(stat -c %s "$T/slm/sfail.log")" -eq 2048

head -c 2048 /dev/zero > "$T/slm/sok.log"
f=$(slm sok /bin/true)
timeout 3 "$BIN/sentinal" -f "$f" >/dev/null 2>&1
check "slm truncates the log after postcmd succeeds" test "$(stat -c %s "$T/slm/sok.log")" -eq 0

# postcmd too long is refused, never run truncated

head -c 2048 /dev/zero > "$T/slm/slong.log"
f=$(slm slong "/bin/true $(printf '%%path %.0s' $(seq 1300))")
timeout 3 "$BIN/sentinal" -f "$f" >"$T/slm-long.log" 2>&1
check "postcmd too long after expansion is not run" \
	grep -q '^slong: postcmd longer than .* after expansion, not run$' "$T/slm-long.log"
check "postcmd too long after expansion keeps the log" \
	test "$(stat -c %s "$T/slm/slong.log")" -eq 2048

f=$(slm sraw "/bin/true $(head -c 9000 /dev/zero | tr '\0' x)")
"$BIN/sentinal" -f "$f" -v >/dev/null 2>&1
check "postcmd longer than BUFSIZ in the INI is refused" test $? -ne 0

# fatal signals keep their default action instead of the ignore handler

f=$(ini fatalsig "[fs]
dirname = $T/d
pcrestr = ^nomatch
expire = 1D")
for sig in BUS FPE ILL ABRT; do
	( ulimit -c 0; exec timeout 10 "$BIN/sentinal" -f "$f" -D ) >/dev/null 2>&1 &
	pid=$!
	sleep 1
	pkill -"$sig" -P "$pid" sentinal
	wait "$pid"
	check "SIG$sig terminates sentinal" test $? -ne 124
done

# a trailing slash is dropped only from path keys

f=$(ini slash "[slash]
dirname = $T/d/
template = a.log/
postcmd = cp %file $T/arch/
pcrestr = ^a/
rotatesiz = 1G")
"$BIN/sentinal" -f "$f" -v >"$T/slash.log" 2>&1
check "postcmd keeps its trailing slash" grep -Fxq "postcmd   = cp %file $T/arch/" "$T/slash.log"
check "pcrestr keeps its trailing slash" grep -Fxq "pcrestr   = ^a/" "$T/slash.log"
check "template drops its trailing slash" grep -Fxq "template  = a.log" "$T/slash.log"

# sections whose dfs/exp thread names collide would share SQLite tables

f=$(ini longsect "[abcdefghijkl1]
dirname = $T/d
pcrestr = ^a
expire = 1D

[abcdefghijkl2]
dirname = $T/d
pcrestr = ^b
expire = 1D")
"$BIN/sentinal" -f "$f" -v >"$T/longsect.log" 2>&1
check "sections sharing 11 leading characters are refused" test $? -ne 0
check "table collision error names both sections" \
	grep -q 'sections \[abcdefghijkl1\] and \[abcdefghijkl2\] would share SQLite table' "$T/longsect.log"

f=$(ini casesect "[Logs]
dirname = $T/d
pcrestr = ^a
expire = 1D

[logs]
dirname = $T/d
pcrestr = ^b
expire = 1D")
"$BIN/sentinal" -f "$f" -v >/dev/null 2>&1
check "sections differing only in case are refused" test $? -ne 0

f=$(ini mixsect "[abcdefghijkl1]
dirname = $T/d
pcrestr = ^a
expire = 1D

[abcdefghijkl2]
dirname = $T/d
pcrestr = ^b
diskfree = 1")
"$BIN/sentinal" -f "$f" -v >/dev/null 2>&1
check "long sections with different thread types are accepted" test $? -eq 0

# Directory type hints must preserve recursion, symlink rules, and emptiness.
mkdir -p "$T/scan/other" "$T/scan/empty" "$T/scan/protected" "$T/outside"
touch "$T/scan/keep" "$T/scan/match-top" "$T/scan/other/match-nested" \
	"$T/scan/protected/keep" "$T/outside/match-outside"
ln -s match-top "$T/scan/match-link"
ln -s "$T/outside" "$T/scan/match-dirlink"
ln -s missing "$T/scan/match-dangling"
if "${CC:-cc}" -I. tests/test-findfile.c findfile.c sql.c namematch.c \
	pcrecompile.c rmfile.c strlcpy.c -Wl,--wrap=readdir -pthread \
	-lpcre2-8 -lsqlite3 -o "$T/test-findfile"; then
	check "scan preserves matching, recursion, symlinks, and empty-directory rules" \
		"$T/test-findfile" "$T/scan" 0
	check "scan handles unknown directory entry types" "$T/test-findfile" "$T/scan" 1
else
	check "scan regression test builds" false
fi

# Empty-directory cleanup must match basenames, including in trees with no files.
# A matching parent with an empty child is still nonempty during this scan.

mkdir -p "$T/dirs/mcp-root00/mcp-tppgrM" \
	"$T/dirs/mcp-root00/vscode-typescript-zGIwEx" \
	"$T/dirs/mcp-root00/xmcp-tppgrM" \
	"$T/dirs/mcp-root00/mcp-tppgrM-extra" \
	"$T/dirs/mcp-root00/unrelated/mcp-Ab1234" \
	"$T/dirs/mcp-root00/mcp-parent/mcp-Abc123" \
	"$T/dirs-dfs/mcp-tppgrM" "$T/dirs-dfs/vscode-typescript-zGIwEx"
find "$T/dirs" -type d -exec touch -d '3 days ago' {} +
mkdir "$T/dirs/mcp-root00/mcp-recent" "$T/dirs/mcp-root00/mcp-reused" \
	"$T/dirs/mcp-root00/mcp-future"
touch -d '3 days ago' "$T/dirs/mcp-root00/mcp-reused"
touch "$T/dirs/mcp-root00/mcp-reused/scratch"
rm "$T/dirs/mcp-root00/mcp-reused/scratch"
touch -d 'tomorrow' "$T/dirs/mcp-root00/mcp-future"
mkdir -p "$T/dirs-dfs-aged/mcp-tppgrM" "$T/dirs-dfs-aged/mcp-recent"
touch -d '3 days ago' "$T/dirs-dfs-aged/mcp-tppgrM"
f=$(ini dirs "[dirs]
dirname = $T/dirs/mcp-root00
pcrestr = ^mcp-\w{6}$
expire = 1D
rmdir = true
subdirs = true
terse = false

[dfsdirs]
dirname = $T/dirs-dfs
pcrestr = ^mcp-\w{6}$
diskfree = 100
rmdir = true
subdirs = true
terse = false

[dfsaged]
dirname = $T/dirs-dfs-aged
pcrestr = ^mcp-\w{6}$
diskfree = 100
expire = 1D
rmdir = true
subdirs = true
terse = false")
timeout 5 "$BIN/sentinal" -f "$f" -D >"$T/dirs-dry.log" 2>&1
check "rmdir dry run finds matching empty directories without files" \
	grep -Fxq "dirs: rmdir $T/dirs/mcp-root00/mcp-tppgrM" "$T/dirs-dry.log"
check "rmdir matches nested basenames" \
	grep -Fxq "dirs: rmdir $T/dirs/mcp-root00/unrelated/mcp-Ab1234" "$T/dirs-dry.log"
n=$(grep -c '^dirs: rmdir ' "$T/dirs-dry.log")
check "rmdir dry run lists only the three matching empty directories" test "$n" -eq 3
check "rmdir dry run preserves directories" test -d "$T/dirs/mcp-root00/mcp-tppgrM"
check "dfs rmdir dry run matches empty directory basenames" \
	grep -Fxq "dfsdirs: rmdir $T/dirs-dfs/mcp-tppgrM" "$T/dirs-dry.log"
check "dfs rmdir dry run excludes nonmatching directories" \
	test "$(grep -c '^dfsdirs: rmdir ' "$T/dirs-dry.log")" -eq 1
# diskfree plus expire starts both dfs and exp; each reports the old directory.
check "combined dfs/exp rmdir dry run honors expire" \
	test "$(grep -c '^dfsaged: rmdir ' "$T/dirs-dry.log")" -eq 2
check "dfs rmdir dry run selects the old directory" \
	grep -Fxq "dfsaged: rmdir $T/dirs-dfs-aged/mcp-tppgrM" "$T/dirs-dry.log"

timeout 5 "$BIN/sentinal" -f "$f" >"$T/dirs-live.log" 2>&1
check "rmdir removes matching empty directories" \
	test ! -e "$T/dirs/mcp-root00/mcp-tppgrM" \
	-a ! -e "$T/dirs/mcp-root00/unrelated/mcp-Ab1234" \
	-a ! -e "$T/dirs/mcp-root00/mcp-parent/mcp-Abc123"
check "rmdir preserves nonmatches, nonempty parents, and managed root" \
	test -d "$T/dirs/mcp-root00/vscode-typescript-zGIwEx" \
	-a -d "$T/dirs/mcp-root00/xmcp-tppgrM" \
	-a -d "$T/dirs/mcp-root00/mcp-tppgrM-extra" \
	-a -d "$T/dirs/mcp-root00/mcp-parent" \
	-a -d "$T/dirs/mcp-root00"
check "dfs rmdir removes only matching empty directories" \
	test ! -e "$T/dirs-dfs/mcp-tppgrM" \
	-a -d "$T/dirs-dfs/vscode-typescript-zGIwEx"
check "rmdir preserves fresh, recently emptied, and future-dated directories" \
	test -d "$T/dirs/mcp-root00/mcp-recent" \
	-a -d "$T/dirs/mcp-root00/mcp-reused" \
	-a -d "$T/dirs/mcp-root00/mcp-future"
check "dfs rmdir honors expire during actual removal" \
	test ! -e "$T/dirs-dfs-aged/mcp-tppgrM" \
	-a -d "$T/dirs-dfs-aged/mcp-recent"

# findmnt must not leave an uninitialized mountpoint for statvfs.
if "${CC:-cc}" -I. tests/test-findmnt.c findmnt.c -o "$T/test-findmnt"; then
	check "findmnt clears the mountpoint when the directory is missing" "$T/test-findmnt" "$T"
else
	check "findmnt test builds" false
fi

# A directory modified after an old snapshot must survive the final removal check.
if "${CC:-cc}" -I. tests/test-rmdir-age.c rmfile.c strlcpy.c -o "$T/test-rmdir-age"; then
	check "rmdir rechecks age immediately before removal" "$T/test-rmdir-age" "$T/recheck"
else
	check "directory-age test builds" false
fi

# The dry-run limit counts eligible directories only and is not a SQL error.
# Nonmatches sort first in the database query, before the matching names.

mkdir -p "$T/dirlimit"
touch "$T/dirlimit/keep"
for i in {1..12}; do
	printf -v suffix '%06d' "$i"
	mkdir "$T/dirlimit/mcp-$suffix" "$T/dirlimit/vscode-typescript-$suffix"
	touch -d '3 days ago' "$T/dirlimit/mcp-$suffix"
	printf -v recent 'zz%04d' "$i"
	mkdir "$T/dirlimit/mcp-$recent"
done
f=$(ini dirlimit "[limited]
dirname = $T/dirlimit
pcrestr = ^mcp-\w{6}$
expire = 1D
rmdir = true
terse = false

[quiet]
dirname = $T/dirlimit
pcrestr = ^mcp-\w{6}$
expire = 1D
rmdir = true
terse = true")
timeout 5 "$BIN/sentinal" -f "$f" -D >"$T/dirlimit.log" 2>&1
n=$(grep -c "^limited: rmdir $T/dirlimit/mcp-" "$T/dirlimit.log")
check "rmdir dry run limits matching directory reports to ten" test "$n" -eq 10
check "rmdir dry run reports truncation" grep -Fxq 'limited: ...' "$T/dirlimit.log"
check "rmdir dry-run cutoff produces no SQLite error" \
	test "$(grep -c 'sqlite3_step:' "$T/dirlimit.log")" -eq 0
check "terse rmdir dry run keeps the summary" \
	grep -Fxq 'quiet: dry run: 10 empty directories would be removed' "$T/dirlimit.log"
check "terse rmdir dry run suppresses individual reports and truncation" \
	test "$(grep -Ec '^quiet: (rmdir |\.\.\.$)' "$T/dirlimit.log")" -eq 0

# dfs thread must not rescan constantly when nothing can be removed
# (diskfree = 100 is always "low"; nothing matches pcrestr)

mkdir -p "$T/spin"
touch "$T/spin/keep"
f=$(ini spin "[s]
dirname = $T/spin
diskfree = 100
pcrestr = ^nomatch
retmin = 1")
n=$(timeout 8 "$BIN/sentinal" -f "$f" 2>&1 | grep -c 'low free blocks')
check "dfs backs off when nothing is removable ($n reports)" test "$n" -le 2

# pattern helpers

"$BIN/pcretest" '^ex-.*\.zst$' ex-1.log.zst 2>&1 | grep -q '^match:'
check "pcretest matches" test ${PIPESTATUS[1]} -eq 0
"$BIN/pcretest" '^ex-.*\.zst$' ex.log 2>&1 | grep -q '^no match:'
check "pcretest rejects" test ${PIPESTATUS[1]} -eq 0

exit $fail
