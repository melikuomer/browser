// The shipped defaults (#86): the layer under the user's config.txt, in the same grammar
// (config.h). A site entry here says what this browser does on that site until the user says
// otherwise, and the comment above it says why; NOTES.md "#86" has the measurements the ua
// entries come from.
#include "config.h"

const char config_shipped[] =
    "config 1\n"
    // No site is told Chrome's User-Agent yet: measured 2026-10-23 on every saved site fixture
    // and 13 live pages (google, duckduckgo, wikipedia, github, hacker news, sahibinden,
    // facebook, youtube, bbc, reddit, kagi, x, a google search), ours broke none of them (the
    // table: NOTES.md "#86"). A site that refuses ours gets its line here, its reason above it:
    //     # <site>: <what broke with ours, and when it was seen>
    //     site <host> ua chrome
    "";
