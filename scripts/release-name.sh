# Sourced by build.sh, build-windows.sh and build-linux.sh: how a release is named (owner, 2026-10-28,
# "git hash"). A release is out/browser-<commit12>.apk / .exe / -linux, <commit12> being
# `git rev-parse --short=12 HEAD`, so the three files of one release share one name and the name says
# which code they came from. That only holds if the code built is the commit, so a tree with changes
# or untracked files under src, vendor or scripts is refused outright instead of labelled -dirty.
# The commit cannot pin the bytes (builds are not reproducible), which is why the download page
# carries the sha256 next to the name.

# Prints the 12-char commit of $ROOT, or exits 4 if the build inputs differ from it.
release_commit() {
    local changes
    changes=$(git -C "$ROOT" status --porcelain --untracked-files=all -- src vendor scripts)
    if [ -n "$changes" ]; then
        echo "refusing a release build: src, vendor or scripts differ from HEAD, so out/browser-<commit>.* would name code it was not built from. Commit first:" >&2
        echo "$changes" >&2
        exit 4
    fi
    git -C "$ROOT" rev-parse --short=12 HEAD
}

# release_place <built file> <release path>: moves the fresh build to its release name. A name that
# already exists keeps its bytes: a second build of one commit gives different bytes, and the first
# may already be on a published page under its sha256. The new build stays at <built file>.
release_place() {
    local built=$1 target=$2
    if [ -e "$target" ] && ! cmp -s "$built" "$target"; then
        echo "refusing to replace $target: it already holds other bytes of this commit (sha256 $(sha256sum "$target" | cut -d' ' -f1)); this build is left at $built" >&2
        exit 5
    fi
    mv -f "$built" "$target"
}
