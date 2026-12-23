# A pretend GitHub and GitLab on localhost, a pretend pkexec and pacman. Source after lib.sh.
export HOME=/tmp/home XDE_UPDATE_KIND=pacman; mkdir -p $HOME
W=/tmp/web; F=/tmp/fakebin; mkdir -p $W/gh $W/gl $F
PK=xplora-de-9.9.9-1-x86_64.pkg.tar.zst
head -c 300000 /dev/urandom > $W/gh/$PK; cp $W/gh/$PK $W/gl/
SUM=$(sha256sum < $W/gh/$PK | cut -d' ' -f1)
list(){ # VERSION [SUM]
  printf 'version=%s\ndate=2027-01-02\nnew=Windows stick to each other\nnew=Second thing\npacman=%s 300000 %s\n' $1 ${2:-$SUM} $PK | tee $W/gh/update.txt > $W/gl/update.txt; }
list 9.9.9
( cd $W && exec python3 -m http.server 8099 --bind 127.0.0.1 >/tmp/web.log 2>&1 ) & WEB=$!
B=http://127.0.0.1:8099
export XDE_UPDATE_GITHUB=$B/gh XDE_UPDATE_GITLAB=$B/gl
cat > $F/pkexec <<'P'
#!/bin/sh
# the real one clears the environment and answers 126 when the window is closed
[ -e /tmp/no-password ] && exit 126
shift
exec env -i XDE_UPDATE_PATH=/tmp/fakebin:/usr/bin XDE_UPDATE_GITHUB=$XDE_UPDATE_GITHUB XDE_UPDATE_GITLAB=$XDE_UPDATE_GITLAB \
  sh /proj/data/update/xde-update-root "$@"
P
cat > $F/pacman <<'P'
#!/bin/sh
case "$1" in -Qqo) exit 1 ;; esac
printf 'loading packages...\n\033[1m:: Processing package changes...\033[0m\n'
for i in 1 2 3; do echo "($i/3) upgrading step $i"; sleep ${STEP:-0.3}; done
[ -e /tmp/pacman-breaks ] && { echo "error: failed to commit transaction"; exit 1; }
sha256sum "$4" | cut -d' ' -f1 > /tmp/installed; echo "$*" > /tmp/installed.args
P
sed -i 's/${STEP:-0.3}/$(cat \/tmp\/step 2>\/dev\/null || echo 0.3)/' $F/pacman
printf '#!/bin/sh\nexec sh /proj/build/xde-update "$@"\n' > $F/xde-update
chmod +x $F/*; export PATH=$F:$PATH
for i in $(seq 40); do curl -fs $B/gh/update.txt >/dev/null && break; sleep 0.1; done
