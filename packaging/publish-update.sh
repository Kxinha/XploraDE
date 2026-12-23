#!/usr/bin/env bash
# Publishes an update of Xplora DE, with NO release: the packages and update/update.txt go on the
# main branch of GitHub and GitLab, and Settings > About > Check for updates (or xde-update) of every
# copy from 0.8.0 on finds them. A release is only for people who install it for the first time.
#   packaging/publish-update.sh VERSION "what changed for the user" ["more" ...]
# Commit the code first: the tree must be clean and on main. VERSION must already be in meson.build,
# packaging/PKGBUILD and packaging/xplora-de.spec.
# It also puts the new version in the install commands of the README.
set -euo pipefail
TOP="$(cd "$(dirname "$0")/.." && pwd)"; cd "$TOP"
die() { echo "$*" >&2; exit 1; }
[ $# -ge 2 ] || die 'usage: packaging/publish-update.sh VERSION "note" ["note" ...]'
VERSION=$1; shift
HAVE=$(sed -n "1s/.*version: '\([^']*\)'.*/\1/p" meson.build)
[ "$VERSION" = "$HAVE" ] || die "meson.build says $HAVE, not $VERSION"
[ "$(git rev-parse --abbrev-ref HEAD)" = main ] || die "not on main"
[ -z "$(git status --porcelain)" ] || { git status --short >&2; die "commit the code first, the tree is not clean"; }
OLD=$(sed -n 's/^version=//p' update/update.txt 2>/dev/null || true)
[ "$OLD" != "$VERSION" ] || die "$VERSION is already published, raise the version"
for n in "$@"; do case "$n" in *$'\n'*) die "one line per note" ;; esac; done

echo "==> packages"
packaging/build.sh
declare -A F=([pacman]="xplora-de-$VERSION-1-x86_64.pkg.tar.zst" [deb]="xplora-de_$VERSION-1_amd64.deb"
  [rpm]="xplora-de-$VERSION-1.x86_64.rpm" [appimage]="Xplora-DE-$VERSION-x86_64.AppImage")
echo "==> update/ for $VERSION"
mkdir -p update
git rm -q --ignore-unmatch 'update/xplora-de*' 'update/Xplora-DE*'
mkdir -p update
{
  echo "# The newest version of Xplora DE. xde-update reads this file."
  echo "version=$VERSION"
  echo "date=$(date -u +%F)"
  printf 'new=%s\n' "$@"
  for k in pacman deb rpm appimage; do
    cp "dist/${F[$k]}" update/
    echo "$k=$(sha256sum < "update/${F[$k]}" | cut -d' ' -f1) $(stat -c %s "update/${F[$k]}") ${F[$k]}"
  done
} > update/update.txt
cat update/update.txt
# the install commands of the README point at these files
sed -i -E "s/(xplora-de[-_])[0-9]+(\.[0-9]+)+(-1[-_.](x86_64|amd64))/\1$VERSION\3/g; s/(Xplora-DE-)[0-9]+(\.[0-9]+)+(-x86_64)/\1$VERSION\3/g" README.md
git add -f update README.md
git commit -q -m "Update $VERSION: $1" -m "Published as an update (update/update.txt), no release."

echo "==> push main to GitHub and GitLab"
git push -q origin main
git push -q gitlab main

echo "==> both sites serve it"
for url in ${XDE_PUBLISHED:-https://raw.githubusercontent.com/Kxinha/XploraDE/main/update https://gitlab.com/kxinha/XploraDE/-/raw/main/update}; do
  for i in $(seq 30); do
    if curl -fsSL "$url/update.txt" 2>/dev/null | cmp -s - update/update.txt; then echo "ok $url"; break; fi
    [ "$i" = 30 ] && die "still old after 5 minutes: $url"
    sleep 10
  done
done
echo "==> Xplora DE $VERSION is out as an update"
