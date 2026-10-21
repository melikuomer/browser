#!/usr/bin/env bash
# Recreates the pinned test262 subset tests/test262/run.sh runs (#61): a sparse, blob-filtered
# checkout of tc39/test262 at the commit quickjs-ng pins (v0.17.0 and master 270b8c974a both
# pin 5ef1e572), ~91 MB, 18384 test files, outside the repo on purpose.
#   scripts/test262-checkout.sh [dir, default ~/tools/test262-subset]
set -euo pipefail
DIR=${1:-$HOME/tools/test262-subset}
COMMIT=5ef1e5723be95296f36afb0386676fed0205869c
mkdir -p "$DIR"
cd "$DIR"
[ -d .git ] || { git init -q; git remote add origin https://github.com/tc39/test262; }
git config core.sparseCheckout true
printf '%s\n' /harness/ /test/built-ins/Array/ /test/built-ins/Object/ /test/built-ins/String/ /test/built-ins/JSON/ \
    /test/built-ins/Function/ /test/built-ins/Promise/ /test/built-ins/Map/ /test/built-ins/Set/ /test/built-ins/Symbol/ \
    /test/built-ins/Error/ /test/built-ins/RegExp/ /test/language/expressions/template-literal/ \
    /test/language/computed-property-names/ /test/language/expressions/object/ /test/language/statements/class/ \
    /test/language/expressions/call/ /test/language/statements/for-in/ /test/language/module-code/ > .git/info/sparse-checkout
timeout 1800 git fetch -q --depth 1 --filter=blob:none origin "$COMMIT"
timeout 1800 git checkout -q FETCH_HEAD
echo "$(find test -name '*.js' | wc -l) test files at $COMMIT"
