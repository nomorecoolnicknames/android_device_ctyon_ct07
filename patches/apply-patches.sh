#!/bin/bash
#
# Apply the ROM tree patches for the Ctyon CT07.
#
#   device/bird/ct07/patches/apply-patches.sh [ROM root]
#
# lineage-16.0: every patch is applied with "git am" on the checked-out revision of its
# project. Patches whose subject is already in the project's recent history
# are skipped, so the script can be re-run, e.g. after a repo sync.
#

set -e

VERSION=${CT07_PATCH_SET:-lineage-18.1}
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${1:-$HERE/../../../..}" && pwd)"
PATCHES="$HERE/$VERSION"

if [ ! -f "$ROOT/build/envsetup.sh" ] && [ ! -f "$ROOT/build/make/envsetup.sh" ]; then
    echo "$ROOT does not look like a ROM tree" >&2
    exit 1
fi

if ! git config user.email > /dev/null; then
    export GIT_COMMITTER_NAME="ct07 patches"
    export GIT_COMMITTER_EMAIL="ct07-patches@localhost"
fi

failed=0
for dir in $(cd "$PATCHES" && find . -name '*.patch' -printf '%h\n' | sort -u); do
    project="${dir#./}"
    repo="$ROOT/$project"
    if [ "${CT07_PATCH_SET:-lineage-18.1}" != lineage-16.0 ]; then
        echo "== $project (patch -p1)"
        for patch in "$PATCHES/$project"/*.patch; do
            # Check "already applied" first: a patch that only adds lines can
            # apply a second time when its context is still there.
            if patch -p1 -R -s -f --dry-run -d "$repo" < "$patch" > /dev/null 2>&1; then
                echo "   already: $(basename "$patch")"
            elif patch -p1 -s -f --dry-run -d "$repo" < "$patch" > /dev/null 2>&1; then
                patch -p1 -s -f -d "$repo" < "$patch" && echo "   applied: $(basename "$patch")"
            else
                echo "!! failed: $project/$(basename "$patch")" >&2
                failed=1
            fi
        done
        continue
    fi
    echo "== $project"
    applied="$(git -C "$repo" log --format=%s -n 500)"
    for patch in "$PATCHES/$project"/*.patch; do
        subject="$(git mailinfo /dev/null /dev/null < "$patch" | sed -n 's/^Subject: //p')"
        if grep -qxF "$subject" <<< "$applied"; then
            echo "   applied: $subject"
            continue
        fi
        if git -C "$repo" am -3 -q "$patch"; then
            echo "   ok:      $subject"
        else
            git -C "$repo" am --abort || true
            echo "!! $project: $subject does not apply" >&2
            failed=1
            break
        fi
    done
done

# Binary fixes to prebuilt blobs. vendor/ctyon/ct07 is extracted fresh and is
# not a git project, so these run on every build; each one checks the sha256
# of what it patches and leaves an already patched file alone.
MALI="$ROOT/vendor/ctyon/ct07/proprietary/lib/egl/libGLES_mali.so"
if [ -f "$MALI" ]; then
    echo "== vendor/ctyon/ct07 proprietary/lib/egl/libGLES_mali.so"
    python3 "$HERE/blobs/mali_zfix.py" "$MALI" "$MALI" || failed=1
fi

exit $failed
