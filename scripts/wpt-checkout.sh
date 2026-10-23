#!/usr/bin/env bash
# Recreates the sparse, pinned web-platform-tests checkout the milestone 10 harness runs
# (tests/wpt/): ~138 MB, outside the repo on purpose.
#   scripts/wpt-checkout.sh [dir, default ~/tools/wpt]
set -euo pipefail
DIR=${1:-$HOME/tools/wpt}
COMMIT=819e9fa2265c0639a4f64b9d125d6424335266a4
if [ ! -d "$DIR/.git" ]; then
    timeout 1800 git clone --filter=blob:none --no-checkout https://github.com/web-platform-tests/wpt.git "$DIR"
fi
cd "$DIR"
git sparse-checkout init --no-cone
git sparse-checkout set /resources/ /common/ /fonts/Ahem.ttf /fonts/ahem.css /dom/ /html/syntax/ /html/semantics/ /html/dom/ \
    /html/resources/ /css/support/ /css/reference/ /css/CSS2/ /css/css-flexbox/ /css/css-display/ /css/selectors/ /css/css-cascade/ \
    /css/css-backgrounds/ /css/css-text/ /css/css-position/ /css/css-box/ /css/css-sizing/ /custom-elements/ /shadow-dom/ /url/ \
    /fetch/api/ /xhr/ /images/ \
    /interfaces/ /html/canvas/resources/ /wai-aria/scripts/ /web-animations/testcommon.js /web-animations/resources/ \
    /streams/ /encoding/streams/ /encoding/resources/ /workers/
timeout 1800 git checkout "$COMMIT"
git log -1 --format='%H %cd'
