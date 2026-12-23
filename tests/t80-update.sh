# xde-update without the window: finds, checks, installs, and refuses what is not the published package.
source /proj/tests/lib.sh; source /proj/tests/update-lib.sh
V=$(sed -n "1s/.*version: '\([^']*\)'.*/\1/p" /proj/meson.build)
u(){ xde-update "$@" >/tmp/o 2>&1; RC=$?; }
reset(){ rm -f /tmp/installed /tmp/no-password /tmp/pacman-breaks; }
u check; cat /tmp/o; check "check: new version, exit 10" "[ $RC = 10 ] && grep -q '9.9.9 is available (2027-01-02)' /tmp/o && grep -q '  \* Second thing' /tmp/o"
check "check installs nothing" "[ ! -e /tmp/installed ]"
echo n | xde-update >/tmp/o 2>&1; check "asks, and no means no" "grep -q 'Nothing was changed' /tmp/o && [ ! -e /tmp/installed ]"
echo y | xde-update >/tmp/o 2>&1; cat /tmp/o
check "yes installs exactly the published file" "[ \"\$(cat /tmp/installed)\" = $SUM ] && grep -q '^-U --noconfirm .*/$PK' /tmp/installed.args"
check "no marks for the window in a terminal" "! grep -q '^@' /tmp/o"
check "no copy left in the cache or in /var/tmp" "[ -z \"\$(ls $HOME/.cache/xplora-de /var/tmp | grep -i 'xplora-de-\|xde-update')\" ]"
reset; list $V; u install; check "same version: nothing to do, exit 0" "[ $RC = 0 ] && grep -q 'is the newest version' /tmp/o && [ ! -e /tmp/installed ]"
list 0.1.0; u install; check "an older version is never installed" "[ $RC = 0 ] && [ ! -e /tmp/installed ]"
list 0.10.0; u check; check "0.10.0 counts as newer than $V" "[ $RC = 10 ]"
list 9.9.9; mv $W/gh /tmp/gh-off; u install
check "GitHub down: list and package from GitLab" "[ $RC = 0 ] && grep -q 'from GitLab' /tmp/o && [ \"\$(cat /tmp/installed)\" = $SUM ]"
mv $W/gl/update.txt /tmp/u1; u check # GitHub's is away already
check "no list on either site (404): says that, not that the internet is down" "[ $RC = 1 ] && grep -q 'no list of updates on GitHub or GitLab' /tmp/o && ! grep -q internet /tmp/o"
mv /tmp/u1 $W/gl/update.txt
mv $W/gl /tmp/gl-off; reset; G=$XDE_UPDATE_GITHUB; XDE_UPDATE_GITHUB=http://127.0.0.1:1/gh; u check; XDE_UPDATE_GITHUB=$G # nobody listens there
check "both down: says so, exit 1" "[ $RC = 1 ] && grep -q 'neither GitHub nor GitLab' /tmp/o"
mv /tmp/gh-off $W/gh; mv /tmp/gl-off $W/gl
echo tampered >> $W/gh/$PK; u install
check "changed file on GitHub: thrown away, the good one from GitLab goes in" "[ $RC = 0 ] && grep -q 'not the file the project published' /tmp/o && [ \"\$(cat /tmp/installed)\" = $SUM ]"
reset; echo tampered >> $W/gl/$PK; u install
check "changed on both: nothing installed" "[ $RC = 1 ] && [ ! -e /tmp/installed ] && grep -q 'Nothing was changed' /tmp/o"
printf '<html>404 pretending to be fine</html>' > $W/gh/update.txt; u check; check "a web page instead of the list: next site" "[ $RC = 10 ] && grep -q 'makes no sense' /tmp/o"
printf 'version=9.9.9;touch /tmp/pwned\npacman=%s 5 ../../x\n' $SUM | tee $W/gh/update.txt > $W/gl/update.txt; u install
check "commands or paths in the list are refused" "[ $RC = 1 ] && [ ! -e /tmp/pwned ] && [ ! -e /tmp/installed ]"
# the root half on its own
list 9.9.9; echo evil > /tmp/$PK; cp /tmp/$PK /tmp/other.pkg.tar.zst
pkexec x pacman github /tmp/other.pkg.tar.zst >/tmp/o 2>&1; RC=$?
check "root half refuses any other package" "[ $RC != 0 ] && [ ! -e /tmp/installed ] && grep -q 'not the published package' /tmp/o"
pkexec x pacman http://evil/ /tmp/$PK >/tmp/o 2>&1; check "and any other site" "[ $? != 0 ] && [ ! -e /tmp/installed ]"
cp /tmp/web/gh/$PK /tmp/good; truncate -s 300000 /tmp/good $W/gh/$PK $W/gl/$PK
touch /tmp/no-password; u install; check "password window closed: nothing changed, exit 1" "[ $RC = 1 ] && grep -q 'password was not given' /tmp/o && [ ! -e /tmp/installed ]"
reset; touch /tmp/pacman-breaks; u install; check "package manager fails: its message and exit 1" "[ $RC = 1 ] && grep -q 'failed to commit' /tmp/o && grep -q 'stopped with code 1' /tmp/o"
XDE_UPDATE_KIND=source u install; check "built from source: only tells" "grep -q 'built from source' /tmp/o"
xde-update --help | grep -q 'only look'; check "--help" "[ $? = 0 ]"
kill $WEB
summary
