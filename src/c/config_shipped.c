// The shipped defaults (#86): the layer under the user's config.txt, in the same grammar
// (config.h). A site entry here says what this browser does on that site until the user says
// otherwise, and the comment above it says why; NOTES.md "#86" has the measurements the ua
// entries come from.
#include "config.h"

// The settings both layouts share. A site line added here reaches the desktop and the phone alike.
#define CONFIG_SHIPPED_SETTINGS "config 1\n"

const char config_shipped[] =
    CONFIG_SHIPPED_SETTINGS
    // No site is told Chrome's User-Agent yet: measured 2026-10-23 on every saved site fixture
    // and 13 live pages (google, duckduckgo, wikipedia, github, hacker news, sahibinden,
    // facebook, youtube, bbc, reddit, kagi, x, a google search), ours broke none of them (the
    // table: NOTES.md "#86"). A site that refuses ours gets its line here, its reason above it:
    //     # <site>: <what broke with ours, and when it was seen>
    //     site <host> ua chrome
    //
    // The desktop window (#105): the chrome is panels, and this is today's chrome as a layout.
    // A column (2) holding the tab strip and the toolbar at their fixed heights and the page
    // under them, beside (below) the console: 40 % of the window, at least 140 px, and nothing
    // while it is closed (its extent goes to the column). A user line with the same id replaces
    // one of these (say, "panel 4 layout 1 toolbar 40px" moves the URL field to the bottom);
    // panel.add puts views beside the page. chrome.c chrome_default_layout is the same
    // arithmetic for a skin that has no answer from the core yet; tests/test_chrome.c holds the
    // two equal.
    "panel 1 layout 0 split-y 1\n"
    "panel 2 layout 1 split-y 0.6\n"
    "panel 3 layout 2 tabs 34px\n"
    "panel 4 layout 2 toolbar 40px\n"
    "panel 5 layout 2 page 1\n"
    "panel 6 layout 1 console 0.4,140px\n";

// The phone (#107), when android.chrome is core: today's native bottom bar as a layout. The page on
// top, then the console (open: 40 %, at least 140 px), the tab strip (room only while the tabs
// button shows it: the skin posts PANEL_AREA_NO_TABS otherwise) and the toolbar last, 48 px, within
// thumb reach. The ids are the desktop's for the same pieces, so "panel 4 ..." is the toolbar in
// both files. No column: nothing shares the page's width here. chrome.c chrome_phone_layout is the
// same arithmetic (tests/test_chrome.c holds the two equal).
const char config_shipped_phone[] =
    CONFIG_SHIPPED_SETTINGS
    "panel 1 layout 0 split-y 1\n"
    "panel 5 layout 1 page 0.6\n"
    "panel 6 layout 1 console 0.4,140px\n"
    "panel 3 layout 1 tabs 40px\n"
    "panel 4 layout 1 toolbar 48px\n";
