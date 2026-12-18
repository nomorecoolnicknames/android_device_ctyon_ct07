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
        # .ct07-patches lists the patches applied to this project. A patch that
        # only adds lines can apply a second time, and a later patch on the same
        # lines hides an earlier one from the reverse check, so the list decides.
        stamp="$repo/.ct07-patches"
        for patch in "$PATCHES/$project"/*.patch; do
            name="$(basename "$patch")"
            if [ -f "$stamp" ] && grep -qxF "$name" "$stamp"; then
                echo "   already: $name"
            elif patch -p1 -R -s -f --dry-run -d "$repo" < "$patch" > /dev/null 2>&1; then
                echo "   already: $name" && echo "$name" >> "$stamp"
            elif patch -p1 -s -f --dry-run -d "$repo" < "$patch" > /dev/null 2>&1; then
                patch -p1 -s -f -d "$repo" < "$patch" && echo "   applied: $name" && echo "$name" >> "$stamp"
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
for lib in libcam.client.so libcam.camadapter.so libcam.camnode.so libcam.sdkclient.so \
           libcam.utils.sensorlistener.so libcam3_app.so libcam3_hwnode.so \
           libcam3_hwpipeline.so libcam3_utils.so; do
    f="$ROOT/vendor/ctyon/ct07/proprietary/lib/$lib"
    [ -f "$f" ] || continue
    echo "== vendor/ctyon/ct07 proprietary/lib/$lib"
    python3 "$HERE/blobs/thread_rux.py" "$f" "$f" || failed=1
done
CPUCTRL="$ROOT/vendor/ctyon/ct07/proprietary/lib/libcam.utils.cpuctrl.so"
if [ -f "$CPUCTRL" ]; then
    echo "== vendor/ctyon/ct07 proprietary/lib/libcam.utils.cpuctrl.so"
    python3 "$HERE/blobs/cpuctrl_noperf.py" "$CPUCTRL" "$CPUCTRL" || failed=1
fi

MNL="$ROOT/vendor/ctyon/ct07/proprietary/lib/libmnl.so"
if [ -f "$MNL" ]; then
    echo "== vendor/ctyon/ct07 proprietary/lib/libmnl.so"
    python3 "$HERE/blobs/mnl_mutex.py" "$MNL" "$MNL" || failed=1
fi

exit $failed
