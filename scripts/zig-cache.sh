# Sourced by every script that compiles with zig (env.sh's cc, gcc and clang are zig cc too).
# zig's default global cache, ~/.cache/zig, is shared by every worktree and never pruned: it grew
# to 15 GB of this VM's 47 GB disk (2026-11-04). Under the worktree's out/ it goes when that out/
# is deleted, at the price of a cold first build per worktree (compiler_rt, libc, mingw objects).
# A caller that already set ZIG_GLOBAL_CACHE_DIR keeps it.
export ZIG_GLOBAL_CACHE_DIR=${ZIG_GLOBAL_CACHE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/out/zig-cache}
