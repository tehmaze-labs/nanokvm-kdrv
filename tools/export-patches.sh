#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Export the Team D patch sets as git format-patch series with a cover
# letter: patches/<name>/. Each series applies with "git am" on top of its
# vendor base branch.
set -eu
cd "$(dirname "$0")/.."
export_one() {  # name base branch
	git rev-parse -q --verify "$3" >/dev/null || { echo "$1: no branch $3, skipped"; return 0; }
	out=patches/$1
	rm -rf "$out"
	git -c "branch.$3.description=$(cat tools/cover/$1.txt)" format-patch -q --cover-letter --cover-from-description=subject --no-signature -o "$out" \
		--subject-prefix="PATCH $1" "$2..$3"
	echo "$1: $(ls "$out" | grep -vc '^0000') patches on $2 ($(git rev-parse --short "$2")), $3 at $(git rev-parse --short "$3")"
}
export_one mipi-rx vendor/sipeed-interdrv nanokvm/mipi-rx
# The vc-driver base is 5ed7cc28 with the include, base and sys trees of
# Sipeed a4d86224 (vendor files only, commit efcc59b; KD-S2 3.1).
export_one vc-driver vendor/sophgo-osdrv-5ed7cc2-sipeed nanokvm/vc-driver
