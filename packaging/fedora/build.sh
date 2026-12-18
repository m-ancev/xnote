#!/usr/bin/env bash
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
spec=packaging/fedora/xnote.spec
git diff --quiet HEAD -- || { echo "Commit tracked changes before building HEAD." >&2; exit 1; }
version=$(awk '/^Version:/{print $2}' "$spec")
top=$(mktemp -d)
trap 'rm -rf "$top"' EXIT
mkdir -p "$top/SOURCES" dist
git archive --prefix="xnote-$version/" --format=tar.gz HEAD > "$top/SOURCES/xnote-$version.tar.gz"
rpmbuild -ba --define "_topdir $top" --define "_rpmdir $PWD/dist" --define "_srcrpmdir $PWD/dist" "$spec"
