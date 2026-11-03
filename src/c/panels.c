// Panels (#104): the panel tree derived from config each refresh, per-panel state, and the
// refresh that turns each view's rows into a display list for the skin. NOTES.md "#104".
//
// Nothing here owns a panel. A panel is a config line (its place, its source, its tab) and a
// PanelState slot (its scroll and expansion) found by its id; the tree, the rows and the lists
// live in Browser.panel_frame for one refresh. So a closed tab, a removed line or a source name a
// later build dropped are lookups that find nothing: a "gone" row, never a dangling read.
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "browser_internal.h"
#include "chrome.h"
#include "error_log.h"
#include "panels.h"

// ---- per-panel state ---------------------------------------------------------------------------------

PanelState *panel_state(PanelState *states, uint32_t panel, uint64_t refresh)
{
    PanelState *free_slot = NULL;
    PanelState *oldest = &states[0];
    for (uint32_t index = 0; index < PANEL_STATE_COUNT; index++) {
        PanelState *state = &states[index];
        if (state->panel == panel) {
            state->touched = refresh;
            return state;
        }
        if (!free_slot && (state->panel == 0 || refresh - state->touched > PANEL_STATE_IDLE_REFRESHES))
            free_slot = state;
        if (state->touched < oldest->touched)
            oldest = state;
    }
    // More live panels than slots (32 on screen at once is not a layout anyone uses): the least
    // recently touched one loses its scroll and expansion.
    PanelState *state = free_slot ? free_slot : oldest;
    memset(state, 0, sizeof *state);
    state->panel = panel;
    state->touched = refresh;
    return state;
}

int panel_state_toggled(const PanelState *state, uint64_t key)
{
    for (uint32_t index = 0; index < state->toggled_count; index++) {
        if (state->toggled[index] == key)
            return 1;
    }
    return 0;
}

void panel_state_toggle(PanelState *state, uint64_t key)
{
    for (uint32_t index = 0; index < state->toggled_count; index++) {
        if (state->toggled[index] == key) {
            state->toggled[index] = state->toggled[--state->toggled_count];
            return;
        }
    }
    // Full: the oldest toggle is forgotten (its row goes back to the source's default).
    if (state->toggled_count == PANEL_TOGGLED_LIMIT) {
        memmove(state->toggled, state->toggled + 1, (PANEL_TOGGLED_LIMIT - 1) * sizeof state->toggled[0]);
        state->toggled_count--;
    }
    state->toggled[state->toggled_count++] = key;
}


// ---- the tree from config ----------------------------------------------------------------------------

static int is_layout(const ConfigEntry *entry)
{
    return entry->key == CONFIG_LAYOUT && entry->scope == CONFIG_SCOPE_PANEL;
}

uint32_t panel_largest_id(const ConfigTree *config)
{
    uint32_t largest = 0;
    for (uint32_t index = 0; config && index < config->count; index++) {
        const ConfigEntry *entry = &config->entries[index];
        if (is_layout(entry) && entry->tab > largest)
            largest = entry->tab;
    }
    return largest;
}

static int32_t node_index(const PanelTree *tree, uint32_t id)
{
    for (uint32_t index = 0; index < tree->count; index++) {
        if (tree->nodes[index].id == id)
            return (int32_t)index;
    }
    return -1;
}

static const char *kind_word(uint8_t kind)
{
    static const char *const words[] = {"?", "split-x", "split-y", "page", "view", "tabs", "toolbar", "console", "stack"};
    return kind < sizeof words / sizeof words[0] ? words[kind] : "?";
}

static int is_split(uint8_t kind)
{
    return kind == PANEL_SPLIT_X || kind == PANEL_SPLIT_Y;
}

// One sentence for about:log about a line the tree could not use. The tree is rebuilt every
// refresh; panels_run sends these to the error log once per config generation.
static void problem(PanelTree *tree, Arena *arena, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void problem(PanelTree *tree, Arena *arena, const char *format, ...)
{
    char line[200];
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (written <= 0)
        return;
    size_t length = (size_t)written < sizeof line ? (size_t)written : sizeof line - 1;
    if (tree->problems_length + length + 2 > 2048)
        return;
    char *grown = arena_push(arena, tree->problems_length + length + 2);
    if (!grown)
        return;
    memcpy(grown, tree->problems, tree->problems_length);
    memcpy(grown + tree->problems_length, line, length);
    grown[tree->problems_length + length] = '\n';
    tree->problems_length += length + 1;
    grown[tree->problems_length] = 0;
    tree->problems = grown;
}

// Whether a node takes no room: a closed console, a duplicate piece, a stacked tab not shown
// (its siblings get its extent).
// area_flags: browser_post_panel_area's (PANEL_AREA_*). A closed console and a tab strip the phone
// keeps hidden take no room (#105, #107); tests and edits without a window pass 1 (console open,
// tabs shown).
static int is_hidden(const PanelNode *node, int area_flags)
{
    if (node->kind == PANEL_CONSOLE && !(area_flags & PANEL_AREA_CONSOLE))
        return 1;
    if (node->kind == PANEL_TABS && (area_flags & PANEL_AREA_NO_TABS))
        return 1;
    return node->duplicate || node->stacked;
}

// Walks the tree from the root as place() will and names the pages and each chrome piece: the
// first tab strip and console met win and later ones are duplicates that take no room. Pages
// may come up to PANEL_PAGES times (#106: two pages side by side, each with the URL field of
// its column).
static void claim(PanelTree *tree, Arena *arena, int32_t index, uint32_t depth)
{
    PanelNode *node = &tree->nodes[index];
    node->placed = 1;  // reached; place() gives it its rect
    if (node->kind == PANEL_PAGE) {
        if (tree->page_count < PANEL_PAGES)
            tree->pages[tree->page_count++] = index;
        else
            node->duplicate = 1;
        if (tree->page < 0)
            tree->page = index;
    } else if (node->kind == PANEL_TOOLBAR) {
        // A toolbar is a duplicate when another one already serves its page (build_tree, after this).
        if (tree->toolbar < 0)
            tree->toolbar = index;
    } else if (node->kind == PANEL_TABS || node->kind == PANEL_CONSOLE) {
        int32_t *first = node->kind == PANEL_TABS ? &tree->tabs : &tree->console;
        if (*first < 0)
            *first = index;
        else
            node->duplicate = 1;
    }
    if (node->duplicate)
        problem(tree, arena, "panel %u: one %s is placed already; this one takes no room", node->id, kind_word(node->kind));
    if (depth > 16)
        return;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling)
        claim(tree, arena, child, depth + 1);
}

// A split's children share its extent along its axis. Fixed (px) children take theirs first;
// the shares divide what is left in proportion, scaled so they fill it (a hand edit whose shares
// do not sum to 1 still fills the area); a share below its floor gets the floor and the others
// divide the rest. The largest share takes whatever float rounding left over, so the children
// always meet the split's far edge exactly and the default layout's page ends where today's
// arithmetic ends it (window height minus the console). A stack gives its whole rect to the
// child it shows.
static void place(PanelTree *tree, int32_t index, float x, float y, float width, float height, int area_flags, uint32_t depth)
{
    PanelNode *node = &tree->nodes[index];
    node->placed = 1;
    node->x = x;
    node->y = y;
    node->width = width > 0 ? width : 0;
    node->height = height > 0 ? height : 0;
    if (depth > 16)
        return;
    if (node->kind == PANEL_STACK) {
        for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
            if (child == node->shown) {
                place(tree, child, x, y, node->width, node->height, area_flags, depth + 1);
                continue;
            }
            PanelNode *hidden = &tree->nodes[child];
            hidden->placed = 1;
            hidden->stacked = 1;
            hidden->x = x;
            hidden->y = y;
            hidden->width = 0;
            hidden->height = 0;
        }
        return;
    }
    if (!is_split(node->kind))
        return;
    float extent = node->kind == PANEL_SPLIT_X ? node->width : node->height;
    // Pass 1: fixed children, in order, while there is room.
    float left = extent;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
        PanelNode *sibling = &tree->nodes[child];
        sibling->width = 0;  // the extent along the axis, until pass 3 places it
        if (is_hidden(sibling, area_flags) || sibling->fraction > 0)
            continue;
        sibling->width = sibling->pixels < left ? sibling->pixels : left;
        left -= sibling->width;
    }
    // Pass 2: the shares. A share under its floor is pinned to the floor and the rest are divided
    // again without it; each round pins at least one more or stops, so this ends.
    uint8_t pinned[64];
    uint32_t children = 0;
    for (int32_t child = node->first_child; child >= 0 && children < 64; child = tree->nodes[child].next_sibling)
        pinned[children++] = 0;
    float shares_room = left;
    for (uint32_t round = 0; round <= children; round++) {
        float sum = 0;
        float room = shares_room;
        uint32_t position = 0;
        for (int32_t child = node->first_child; child >= 0 && position < 64; child = tree->nodes[child].next_sibling, position++) {
            const PanelNode *sibling = &tree->nodes[child];
            if (is_hidden(sibling, area_flags) || sibling->fraction <= 0)
                continue;
            if (pinned[position])
                room -= sibling->width;
            else
                sum += sibling->fraction;
        }
        if (room < 0)
            room = 0;
        int pinned_more = 0;
        int32_t largest = -1;
        position = 0;
        for (int32_t child = node->first_child; child >= 0 && position < 64; child = tree->nodes[child].next_sibling, position++) {
            PanelNode *sibling = &tree->nodes[child];
            if (is_hidden(sibling, area_flags) || sibling->fraction <= 0 || pinned[position])
                continue;
            float share = sum > 0 ? sibling->fraction / sum * room : 0;
            if (sibling->pixels > 0 && share < sibling->pixels) {
                pinned[position] = 1;
                sibling->width = sibling->pixels < shares_room ? sibling->pixels : shares_room;
                pinned_more = 1;
                continue;
            }
            sibling->width = share;
            if (largest < 0 || sibling->fraction > tree->nodes[largest].fraction)
                largest = child;
        }
        if (!pinned_more) {
            // room minus the others, not the largest's own product: the subtraction is what makes
            // the last edge land on the split's edge.
            if (largest >= 0) {
                float others = 0;
                position = 0;
                for (int32_t child = node->first_child; child >= 0 && position < 64; child = tree->nodes[child].next_sibling, position++) {
                    const PanelNode *sibling = &tree->nodes[child];
                    if (child != largest && !is_hidden(sibling, area_flags) && sibling->fraction > 0 && !pinned[position])
                        others += sibling->width;
                }
                float rest = room - others;
                tree->nodes[largest].width = rest > 0 ? rest : 0;
            }
            break;
        }
    }
    // Pass 3: one after another along the axis.
    float at = node->kind == PANEL_SPLIT_X ? x : y;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
        float along = tree->nodes[child].width;
        if (node->kind == PANEL_SPLIT_X)
            place(tree, child, at, y, along, node->height, area_flags, depth + 1);
        else
            place(tree, child, x, at, node->width, along, area_flags, depth + 1);
        at += along;
    }
}

// #106: the edges a drag may move: between two shown siblings of a split, unless one of them
// is a toolbar (its 40 px are its contents' height) or a tab strip across its own height.
static void find_seams(PanelTree *tree, int area_flags)
{
    for (uint32_t index = 0; index < tree->count; index++) {
        const PanelNode *node = &tree->nodes[index];
        if (!is_split(node->kind) || !node->placed || is_hidden(node, area_flags) || node->width < 1 || node->height < 1)
            continue;
        int32_t before = -1;
        for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
            const PanelNode *sibling = &tree->nodes[child];
            float along = node->kind == PANEL_SPLIT_X ? sibling->width : sibling->height;
            if (is_hidden(sibling, area_flags) || along < 1)
                continue;
            if (before >= 0 && tree->seam_count < PANEL_SEAMS) {
                const PanelNode *first = &tree->nodes[before];
                int fixed = first->kind == PANEL_TOOLBAR || sibling->kind == PANEL_TOOLBAR ||
                            (node->kind == PANEL_SPLIT_Y && (first->kind == PANEL_TABS || sibling->kind == PANEL_TABS));
                if (!fixed) {
                    PanelSeam *seam = &tree->seams[tree->seam_count++];
                    seam->split = node->id;
                    seam->before = first->id;
                    seam->axis = node->kind;
                    if (node->kind == PANEL_SPLIT_X) {
                        seam->x = sibling->x - 3;
                        seam->y = node->y;
                        seam->width = 6;
                        seam->height = node->height;
                    } else {
                        seam->x = node->x;
                        seam->y = sibling->y - 3;
                        seam->width = node->width;
                        seam->height = 6;
                    }
                }
            }
            before = child;
        }
    }
}

static void size_text(float fraction, float pixels, char *text, size_t capacity)
{
    if (fraction <= 0)
        snprintf(text, capacity, "%gpx", (double)pixels);
    else if (pixels > 0)
        snprintf(text, capacity, "%g,%gpx", (double)fraction, (double)pixels);
    else
        snprintf(text, capacity, "%g", (double)fraction);
}

void panel_size_text(const PanelNode *node, char *text, size_t capacity)
{
    size_text(node->fraction, node->pixels, text, capacity);
}

static void tree_clear(PanelTree *tree)
{
    const char *problems = tree->problems;
    size_t problems_length = tree->problems_length;
    memset(tree, 0, sizeof *tree);
    tree->root = -1;
    tree->page = -1;
    tree->tabs = -1;
    tree->toolbar = -1;
    tree->console = -1;
    tree->problems = problems;
    tree->problems_length = problems_length;
}

enum {
    LINES_LAYERED = 0,  // the shipped lines, a user line replacing the one with its id in place
    LINES_SHIPPED = 1,
    LINES_USER = 2,     // the user's lines alone (what the #106 edit commands write)
};

// The tree from the layout lines, placed. 0 when it has no root, no page or no toolbar.
static int build_tree(const ConfigTree *config, Arena *arena, float width, float height, int area_flags, int which, PanelTree *tree)
{
    tree->problems = "";
    tree->problems_length = 0;
    tree_clear(tree);
    uint32_t count = 0;
    for (uint32_t index = 0; config && index < config->count; index++)
        count += is_layout(&config->entries[index]);
    if (count == 0)
        return 0;
    tree->nodes = arena_push(arena, count * sizeof *tree->nodes);
    if (!tree->nodes)
        return 0;
    for (uint32_t index = 0; index < config->count; index++) {
        const ConfigEntry *entry = &config->entries[index];
        if (!is_layout(entry) || (which == LINES_SHIPPED && !entry->shipped) || (which == LINES_USER && entry->shipped))
            continue;
        if (which == LINES_LAYERED) {
            // A user line that replaces a shipped one (the same id) takes the shipped line's place
            // among its siblings, so resizing the tab strip does not move it under the page.
            const ConfigEntry *other = NULL;
            for (uint32_t at = 0; at < config->count && !other; at++) {
                const ConfigEntry *candidate = &config->entries[at];
                if (candidate->shipped != entry->shipped && is_layout(candidate) && candidate->tab == entry->tab)
                    other = candidate;
            }
            if (other && !entry->shipped)
                continue;  // placed where the shipped line it replaces was
            if (other)
                entry = other;
        }
        ConfigPanelLine line;
        char error[160];
        // Checked when the file was read; a failure here would be a bug in that check, and the
        // line is then simply not part of the tree.
        if (config_panel_parse(entry->value, strlen(entry->value), &line, error, sizeof error) != 0)
            continue;
        PanelNode *node = &tree->nodes[tree->count++];
        memset(node, 0, sizeof *node);
        node->id = entry->tab;
        node->parent = line.parent;
        node->kind = line.kind;
        node->shipped = entry->shipped;
        node->fraction = line.fraction;
        node->pixels = line.pixels;
        node->tab = line.tab;
        node->source = line.source ? source_find(line.source, line.source_length) : -1;
        node->source_name = "";
        if (line.source) {
            char *name = arena_push(arena, line.source_length + 1);
            if (name) {
                memcpy(name, line.source, line.source_length);
                name[line.source_length] = 0;
                node->source_name = name;
            }
            if (node->source < 0)
                problem(tree, arena, "panel %u: no source '%s' (about:about lists them); the panel says so", node->id, node->source_name);
        }
        node->first_child = -1;
        node->next_sibling = -1;
        node->shown = -1;
    }
    if (tree->count == 0)
        return 0;
    // Children in file order: each node is appended to its parent's list. A node whose parent is
    // missing, or is not a split or a stack, is left out (nil): it never gets a rect.
    int32_t *last_child = arena_push(arena, tree->count * sizeof *last_child);
    if (!last_child)
        return 0;
    for (uint32_t index = 0; index < tree->count; index++)
        last_child[index] = -1;
    uint8_t *explained = arena_push(arena, tree->count);
    if (!explained)
        return 0;
    memset(explained, 0, tree->count);
    for (uint32_t index = 0; index < tree->count; index++) {
        PanelNode *node = &tree->nodes[index];
        if (node->parent == 0) {
            if (tree->root < 0)
                tree->root = (int32_t)index;
            else {
                problem(tree, arena, "panel %u: a second root (parent 0); panel %u is the root", node->id, tree->nodes[tree->root].id);
                explained[index] = 1;
            }
            continue;
        }
        int32_t parent = node_index(tree, node->parent);
        if (parent < 0 || parent == (int32_t)index) {
            problem(tree, arena, "panel %u: its parent %u is not a panel", node->id, node->parent);
            explained[index] = 1;
            continue;
        }
        uint8_t kind = tree->nodes[parent].kind;
        if (kind == PANEL_STACK && node->kind != PANEL_VIEW) {
            problem(tree, arena, "panel %u: a stack holds views, not a %s", node->id, kind_word(node->kind));
            explained[index] = 1;
            continue;
        }
        if (!is_split(kind) && kind != PANEL_STACK) {
            problem(tree, arena, "panel %u: its parent %u is a %s, not a split or a stack", node->id, node->parent, kind_word(kind));
            explained[index] = 1;
            continue;
        }
        if (last_child[parent] < 0)
            tree->nodes[parent].first_child = (int32_t)index;
        else
            tree->nodes[last_child[parent]].next_sibling = (int32_t)index;
        last_child[parent] = (int32_t)index;
    }
    // A stack shows the child its line names, else its first.
    for (uint32_t index = 0; index < tree->count; index++) {
        PanelNode *node = &tree->nodes[index];
        if (node->kind != PANEL_STACK)
            continue;
        node->shown = node->first_child;
        for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
            if (tree->nodes[child].id == node->tab)
                node->shown = child;
        }
    }
    if (tree->root < 0)
        return 0;
    claim(tree, arena, tree->root, 0);
    // Each toolbar belongs to the first page in its parent's subtree, the nearest such parent
    // up: in the shipped column that is the page under it; in a column a page split made, that
    // column's page.
    for (uint32_t index = 0; index < tree->count; index++) {
        PanelNode *node = &tree->nodes[index];
        if (node->kind != PANEL_TOOLBAR || !node->placed || node->duplicate)
            continue;
        int32_t ancestor = node_index(tree, node->parent);
        for (uint32_t depth = 0; ancestor >= 0 && node->shown < 0 && depth < 17; depth++) {
            // The first page under ancestor, in child order (a small explicit stack: depth <= 17).
            int32_t pending[64];
            uint32_t pending_count = 0;
            pending[pending_count++] = ancestor;
            while (pending_count > 0 && node->shown < 0) {
                int32_t at = pending[--pending_count];
                const PanelNode *candidate = &tree->nodes[at];
                if (candidate->kind == PANEL_PAGE && !candidate->duplicate && candidate->placed) {
                    node->shown = at;
                    break;
                }
                // Children pushed last-first so the first child is looked at first.
                int32_t children[64];
                uint32_t child_count = 0;
                for (int32_t child = candidate->first_child; child >= 0 && child_count < 64; child = tree->nodes[child].next_sibling)
                    children[child_count++] = child;
                while (child_count > 0 && pending_count < 64)
                    pending[pending_count++] = children[--child_count];
            }
            ancestor = tree->nodes[ancestor].parent ? node_index(tree, tree->nodes[ancestor].parent) : -1;
        }
        // One URL field per page: a second toolbar over the same page takes no room.
        for (uint32_t other = 0; node->shown >= 0 && other < index; other++) {
            if (tree->nodes[other].kind == PANEL_TOOLBAR && tree->nodes[other].shown == node->shown && !tree->nodes[other].duplicate) {
                node->duplicate = 1;
                node->shown = -1;
                problem(tree, arena, "panel %u: page %u has a toolbar already; this one takes no room", node->id, tree->nodes[tree->nodes[other].shown].id);
                break;
            }
        }
    }
    // The root takes the whole area whatever its size says: there is nothing beside it.
    place(tree, tree->root, 0, 0, width, height, area_flags, 0);
    for (uint32_t index = 0; index < tree->count; index++) {
        const PanelNode *node = &tree->nodes[index];
        if (!node->placed && !explained[index])
            problem(tree, arena, "panel %u: not reached from the root (its parents make a cycle, or one of them is left out)", node->id);
        if (node->kind == PANEL_VIEW && node->placed && node->width >= 1 && node->height >= 1)
            tree->views++;
    }
    find_seams(tree, area_flags);
    return tree->page >= 0 && tree->toolbar >= 0;
}

void panel_tree_from_config(const ConfigTree *config, Arena *arena, float width, float height, int area_flags, PanelTree *tree)
{
    // The user's lines alone first: an edit command writes the whole layout, in the order the
    // user's file gives it (a tab strip moved to the left must come before what is right of it,
    // which a shipped line's place could not say).
    int user_lines = 0;
    for (uint32_t index = 0; config && index < config->count && !user_lines; index++)
        user_lines = is_layout(&config->entries[index]) && !config->entries[index].shipped;
    if (user_lines && build_tree(config, arena, width, height, area_flags, LINES_USER, tree)) {
        tree->user_only = 1;
        return;
    }
    if (build_tree(config, arena, width, height, area_flags, LINES_LAYERED, tree))
        return;
    // Not usable as written: the shipped layout alone. The user's lines stay in the file (the
    // error log says why they were not used) for whoever fixes them.
    const char *problems = tree->problems;
    size_t problems_length = tree->problems_length;
    int had_root = tree->root >= 0;
    int had_page = tree->page >= 0;
    if (build_tree(config, arena, width, height, area_flags, LINES_SHIPPED, tree)) {
        tree->fallback = 1;
        tree->problems = problems;
        tree->problems_length = problems_length;
        problem(tree, arena, "the layout has %s: the shipped layout is used until config.txt is fixed (or panel.reset)",
                !had_root ? "no root (a line with parent 0)" : !had_page ? "no page" : "no toolbar");
        return;
    }
    tree->problems = "";
    tree->problems_length = 0;
    tree_clear(tree);
}

// ---- rows ------------------------------------------------------------------------------------------

void panels_rows(Browser *browser, int32_t index, uint32_t tab, uint32_t node, const char *filter, BrowserTab *viewer, Arena *arena, uint32_t first,
                 uint32_t capacity, RowSink *sink)
{
    row_sink_begin(sink, arena, first, capacity, NULL, 1);
    SourceContext context;
    memset(&context, 0, sizeof context);
    context.browser = browser;
    context.tab_id = tab;
    context.tab = browser_find_tab(browser, tab);
    context.viewer = viewer;
    context.node = node;
    context.filter = filter;
    context.scratch = arena;
    source_rows(index, sink, &context);
}

// One view's rows for its state's window.
static void view_rows(Browser *browser, const PanelNode *node, PanelState *state, uint32_t first, uint32_t capacity, RowSink *sink)
{
    row_sink_begin(sink, browser->panel_frame, first, capacity, state, 0);
    SourceContext context;
    memset(&context, 0, sizeof context);
    context.browser = browser;
    BrowserTab *active = browser_active(browser);
    context.tab_id = node->tab ? node->tab : active ? active->id : 0;
    context.tab = browser_find_tab(browser, context.tab_id);
    context.node = NODE_NONE;
    context.filter = "";
    context.scratch = browser->panel_frame;
    source_rows(node->source, sink, &context);
}

static uint32_t visible_rows(const PanelNode *node)
{
    float body = node->height - PANEL_HEADER_HEIGHT;
    return body > PANEL_ROW_HEIGHT ? (uint32_t)(body / PANEL_ROW_HEIGHT) : 1;
}

// ---- pages and focus ---------------------------------------------------------------------------------

// The tree as the window has it now (the edits and the input use the same placement the skin
// was sent). Tests without a window get a 1000 x 1000 one.
static void current_tree(Browser *browser, PanelTree *tree)
{
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    float width = browser->panel_area_width > 0 ? browser->panel_area_width : 1000;
    float height = browser->panel_area_height > 0 ? browser->panel_area_height : 1000;
    int area_flags = browser->panel_area_width > 0 ? browser->panel_console_shown : 1;
    panel_tree_from_config(browser->config, arena, width, height, area_flags, tree);
}

static int32_t page_slot(const Browser *browser, uint32_t page)
{
    for (uint32_t slot = 0; slot < PANEL_PAGES; slot++) {
        if (browser->page_panels[slot] == page && page != 0)
            return (int32_t)slot;
    }
    return -1;
}

static uint32_t page_tab(const Browser *browser, uint32_t page)
{
    int32_t slot = page_slot(browser, page);
    return slot >= 0 ? browser->page_tabs[slot] : 0;
}

// Which tab each page shows: the live page is the active tab's (a page already showing it, else
// the page that was live, else the first); a page whose tab closed, or a new one, takes the
// first tab no page shows (none: 0, an empty page that opens a tab when focused). Returns the
// live page's index in tree->pages.
static uint32_t bind_pages(Browser *browser, const PanelTree *tree)
{
    uint32_t panels[PANEL_PAGES];
    uint32_t tabs[PANEL_PAGES];
    for (uint32_t index = 0; index < tree->page_count; index++) {
        panels[index] = tree->nodes[tree->pages[index]].id;
        uint32_t tab = page_tab(browser, panels[index]);
        tabs[index] = tab && browser_find_tab(browser, tab) ? tab : 0;
    }
    BrowserTab *active = browser_active(browser);
    uint32_t active_id = active ? active->id : 0;
    int32_t live = -1;
    for (uint32_t index = 0; index < tree->page_count && live < 0; index++) {
        if (active_id && tabs[index] == active_id)
            live = (int32_t)index;
    }
    for (uint32_t index = 0; index < tree->page_count && live < 0; index++) {
        if (panels[index] == browser->panel_live_page)
            live = (int32_t)index;
    }
    if (live < 0)
        live = 0;
    tabs[live] = active_id;
    for (uint32_t index = 0; index < tree->page_count; index++) {
        if (tabs[index] != 0)
            continue;
        for (uint32_t at = 0; at < browser->tab_count && tabs[index] == 0; at++) {
            uint32_t candidate = browser->tabs[at]->id;
            int shown = 0;
            for (uint32_t other = 0; other < tree->page_count; other++)
                shown |= tabs[other] == candidate;
            if (!shown)
                tabs[index] = candidate;
        }
    }
    memset(browser->page_panels, 0, sizeof browser->page_panels);
    memset(browser->page_tabs, 0, sizeof browser->page_tabs);
    for (uint32_t index = 0; index < tree->page_count; index++) {
        browser->page_panels[index] = panels[index];
        browser->page_tabs[index] = tabs[index];
    }
    browser->panel_live_page = panels[live];
    return (uint32_t)live;
}

// A leaf the keyboard can be in: a page, a shown view, the toolbar or an open console.
static int focusable(const PanelNode *node, int area_flags)
{
    if (!node->placed || is_hidden(node, area_flags) || node->width < 1 || node->height < 1)
        return 0;
    return node->kind == PANEL_PAGE || node->kind == PANEL_VIEW || node->kind == PANEL_TOOLBAR || node->kind == PANEL_CONSOLE;
}

// The focused node, or the live page when the focus names nothing focusable any more.
static int32_t focused_node(Browser *browser, const PanelTree *tree, int area_flags)
{
    int32_t index = browser->panel_focus ? node_index(tree, browser->panel_focus) : -1;
    if (index >= 0 && focusable(&tree->nodes[index], area_flags))
        return index;
    int32_t live = browser->panel_live_page ? node_index(tree, browser->panel_live_page) : -1;
    return live >= 0 ? live : tree->page;
}

// The page's tab becomes the active one (a click into a page that was not live). An empty
// page opens a tab for itself.
static void go_to_page(Browser *browser, uint32_t page)
{
    int32_t slot = page_slot(browser, page);
    uint32_t tab = slot >= 0 ? browser->page_tabs[slot] : 0;
    browser->panel_live_page = page;
    if (!tab || !browser_find_tab(browser, tab)) {
        browser_open_tab(browser);
        BrowserTab *opened = browser_active(browser);
        if (slot >= 0 && opened)
            browser->page_tabs[slot] = opened->id;
        browser_mark_chrome(browser);
        browser->panels_layout_dirty = 1;
        return;
    }
    for (uint32_t index = 0; index < browser->tab_count; index++) {
        if (browser->tabs[index]->id == tab)
            browser_switch_to(browser, index);
    }
    browser->panels_layout_dirty = 1;
}

// ---- the refresh -------------------------------------------------------------------------------------

static uint64_t hash_bytes(uint64_t hash, const void *bytes, size_t length)
{
    const unsigned char *at = bytes;
    for (size_t index = 0; index < length; index++) {
        hash ^= at[index];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

static void copy_rect(PlatformRect *rect, const PanelNode *node)
{
    rect->x = node->x;
    rect->y = node->y;
    rect->width = node->width;
    rect->height = node->height;
}

// The toolbar that belongs to page index (tree index), or -1.
static int32_t toolbar_of(const PanelTree *tree, int32_t page)
{
    for (uint32_t index = 0; index < tree->count; index++) {
        const PanelNode *node = &tree->nodes[index];
        if (node->kind == PANEL_TOOLBAR && node->placed && !node->duplicate && node->shown == page)
            return (int32_t)index;
    }
    return -1;
}

static void refresh(Browser *browser)
{
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    browser->panel_refreshes++;
    float width = browser->panel_area_width;
    float height = browser->panel_area_height;
    int area_flags = browser->panel_console_shown;
    PanelTree tree;
    panel_tree_from_config(browser->config, arena, width, height, area_flags, &tree);
    // What the hand-written lines said that the tree could not use goes to about:log once per
    // config generation (the tree is rebuilt every refresh; the log is not a stream).
    uint32_t generation = browser->config ? browser->config->generation + 1 : 0;
    if (tree.problems_length > 0 && browser->panel_reported_generation != generation) {
        error_log_add(ERROR_CONFIG, 0, CONFIG_FILE_NAME, strlen(CONFIG_FILE_NAME), tree.problems, tree.problems_length, NULL, 0);
        browser->panel_reported_generation = generation;
    }
    PlatformPanels message;
    memset(&message, 0, sizeof message);
    message.laid_out = tree.root >= 0;
    PlatformPage others[PANEL_PAGES];
    uint32_t other_count = 0;
    PlatformSeam seams[PANEL_SEAMS];
    if (tree.root >= 0) {
        // No tree: every rect stays empty, which the skin reads as "use chrome_default_layout".
        uint32_t live = bind_pages(browser, &tree);
        int32_t live_page = tree.pages[live];
        int32_t live_toolbar = toolbar_of(&tree, live_page);
        if (live_toolbar < 0)
            live_toolbar = tree.toolbar;
        const PanelNode *page = &tree.nodes[live_page];
        message.page_x = page->x;
        message.page_y = page->y;
        message.page_width = page->width;
        message.page_height = page->height;
        message.page_id = page->id;
        if (tree.tabs >= 0) {
            copy_rect(&message.tabs, &tree.nodes[tree.tabs]);
            message.tabs_id = tree.nodes[tree.tabs].id;
        }
        copy_rect(&message.toolbar, &tree.nodes[live_toolbar]);
        message.toolbar_id = tree.nodes[live_toolbar].id;
        if (tree.console >= 0) {
            copy_rect(&message.console, &tree.nodes[tree.console]);
            message.console_id = tree.nodes[tree.console].id;
        }
        for (uint32_t index = 0; index < tree.page_count; index++) {
            if (index == live)
                continue;
            const PanelNode *other = &tree.nodes[tree.pages[index]];
            PlatformPage *shown = &others[other_count++];
            memset(shown, 0, sizeof *shown);
            copy_rect(&shown->page, other);
            shown->page_id = other->id;
            shown->tab = browser->page_tabs[index];
            int32_t toolbar = toolbar_of(&tree, tree.pages[index]);
            if (toolbar >= 0 && toolbar != live_toolbar) {
                copy_rect(&shown->toolbar, &tree.nodes[toolbar]);
                shown->toolbar_id = tree.nodes[toolbar].id;
            }
        }
        message.focus = tree.nodes[focused_node(browser, &tree, area_flags)].id;
        for (uint32_t index = 0; index < tree.seam_count; index++) {
            const PanelSeam *seam = &tree.seams[index];
            seams[index].split = seam->split;
            seams[index].before = seam->before;
            seams[index].vertical = seam->axis == PANEL_SPLIT_X;
            seams[index].x = seam->x;
            seams[index].y = seam->y;
            seams[index].width = seam->width;
            seams[index].height = seam->height;
        }
        message.seam_count = tree.seam_count;
    }
    message.other_count = other_count;
    message.others = others;
    message.seams = seams;
    PlatformPanel panels[PANEL_STATE_COUNT];
    uint64_t hashes[PANEL_STATE_COUNT];
    uint32_t count = 0;
    BrowserTab *active = browser_active(browser);
    for (uint32_t index = 0; tree.root >= 0 && index < tree.count && count < PANEL_STATE_COUNT; index++) {
        const PanelNode *node = &tree.nodes[index];
        if (node->kind != PANEL_VIEW || !node->placed || node->width < 1 || node->height < 1)
            continue;
        PanelState *state = panel_state(browser->panel_states, node->id, browser->panel_refreshes);
        uint32_t capacity = visible_rows(node);
        RowSink sink;
        view_rows(browser, node, state, state->first_row, capacity, &sink);
        // Scrolled past the end (rows went away, or a collapse shortened the walk): show the
        // last screenful instead of nothing.
        if (state->first_row > 0 && state->first_row >= sink.total) {
            state->first_row = sink.total > capacity ? sink.total - capacity : 0;
            view_rows(browser, node, state, state->first_row, capacity, &sink);
        }
        // The header: the view's own title, or a stack's titles side by side.
        const PanelNode *stack = NULL;
        int32_t parent = node_index(&tree, node->parent);
        if (parent >= 0 && tree.nodes[parent].kind == PANEL_STACK)
            stack = &tree.nodes[parent];
        const char *titles[16];
        uint32_t title_count = 0;
        uint32_t shown = 0;
        for (int32_t child = stack ? stack->first_child : (int32_t)index; child >= 0 && title_count < 16;
             child = stack ? tree.nodes[child].next_sibling : -1) {
            const PanelNode *titled = &tree.nodes[child];
            char *title = arena_push(arena, 160);
            if (!title)
                break;
            uint32_t tab = titled->tab ? titled->tab : active ? active->id : 0;
            int tab_bound = titled->source >= 0 && source_table[titled->source].target != SOURCE_BROWSER;
            if (stack)
                snprintf(title, 160, "%u %s", titled->id, titled->source_name);
            else if (tab_bound)
                snprintf(title, 160, "%u  %s \xC2\xB7 tab %u%s", titled->id, titled->source_name, tab, titled->tab ? "" : " (active)");
            else
                snprintf(title, 160, "%u  %s", titled->id, titled->source_name);
            if (child == (int32_t)index)
                shown = title_count;
            titles[title_count++] = title;
        }
        int focused = message.focus == node->id;
        size_t length = 0;
        const char *list = table_write_list(&sink, arena, node->width, node->height, titles, title_count, shown, focused, &length);
        if (!list)
            continue;
        PlatformPanel *panel = &panels[count];
        panel->id = node->id;
        panel->x = node->x;
        panel->y = node->y;
        panel->width = node->width;
        panel->height = node->height;
        panel->display_list = list;
        panel->length = length;
        panel->first_row = state->first_row;
        panel->total_rows = sink.total;
        hashes[count] = hash_bytes(0xcbf29ce484222325ull, list, length) ^ ((uint64_t)node->id << 32) ^ (uint64_t)(node->x * 7 + node->y * 13);
        count++;
    }
    // Sent only when something differs from what the skin already has: a quiet panel costs a
    // rebuild and a compare, never a repaint.
    uint64_t shape = hash_bytes(0xcbf29ce484222325ull, &message, offsetof(PlatformPanels, panels));
    shape = hash_bytes(shape, &message.page_id, offsetof(PlatformPanels, others) - offsetof(PlatformPanels, page_id));
    shape = hash_bytes(shape, others, other_count * sizeof others[0]);
    shape = hash_bytes(shape, seams, message.seam_count * sizeof seams[0]);
    int changed = count != browser->panel_sent_count || shape != browser->panel_sent_shape;
    for (uint32_t index = 0; !changed && index < count; index++)
        changed = panels[index].id != browser->panel_sent_ids[index] || hashes[index] != browser->panel_sent_hashes[index];
    // A second page refreshes like a view: its tab's address and title come with the chrome, but
    // which tab it shows can change under it (a tab closed).
    browser->panels_shown = count > 0 || other_count > 0;
    if (!changed)
        return;
    for (uint32_t index = 0; index < count; index++) {
        browser->panel_sent_ids[index] = panels[index].id;
        browser->panel_sent_hashes[index] = hashes[index];
    }
    browser->panel_sent_count = count;
    browser->panel_sent_shape = shape;
    message.count = count;
    message.panels = panels;
    browser->counters.platform_calls++;
    browser->platform.panels(browser->platform.context, &message);
}

int64_t panels_run(Browser *browser)
{
    if (browser->panel_area_width <= 0 || browser->panel_area_height <= 0 || !browser->platform.panels)
        return -1;
    // No view on screen: the rects only move when the area, the console or the layout lines do
    // (panels_layout_dirty). A chrome change (a load's progress, a tab switch) marks panels dirty
    // for the views' sake and here costs this compare, not a tree: the page load path pays
    // nothing for the chrome being panels.
    if (!browser->panels_shown && !browser->panels_layout_dirty) {
        browser->panels_dirty = 0;
        return -1;
    }
    int64_t now = browser_now(browser);
    if (!browser->panels_dirty && !browser->panels_layout_dirty && now < browser->panel_next_ms)
        return browser->panel_next_ms - now;
    browser->panels_dirty = 0;
    browser->panels_layout_dirty = 0;
    refresh(browser);
    browser->panel_next_ms = now + PANEL_REFRESH_MS;
    return browser->panels_shown ? PANEL_REFRESH_MS : -1;
}

void panels_area(Browser *browser, float width, float height, int console_shown)
{
    if (width == browser->panel_area_width && height == browser->panel_area_height && console_shown == browser->panel_console_shown)
        return;
    browser->panel_area_width = width;
    browser->panel_area_height = height;
    browser->panel_console_shown = (uint8_t)console_shown;
    browser->panels_dirty = 1;
    browser->panels_layout_dirty = 1;
}

// ---- layout edits ------------------------------------------------------------------------------------
//
// Every #106 edit works on a flat copy of the layout as the tree has it (one line per node, in
// the tree's order, which is sibling order), changes that copy, and writes it back as the
// user's complete layout in one config generation. The user's lines alone then make the tree
// (panel_tree_from_config tries them first), so the edit decides sibling order freely. A copy
// that comes out the same as the shipped layout (ids aside) writes no lines at all: undoing
// every edit leaves config.txt as it was.

typedef struct LayoutLine {
    uint32_t id;
    uint32_t parent;
    uint8_t kind;
    float fraction;
    float pixels;
    const char *source;  // view: the source's name (the tree's arena)
    uint32_t tab;        // view: its tab (0: active); stack: the shown child's id (0: the first)
} LayoutLine;

typedef struct Layout {
    LayoutLine lines[PANEL_LINES];
    uint32_t count;
    uint32_t next_id;
} Layout;

static void layout_from_tree(const ConfigTree *config, const PanelTree *tree, Layout *layout)
{
    layout->count = 0;
    for (uint32_t index = 0; index < tree->count && layout->count < PANEL_LINES; index++) {
        const PanelNode *node = &tree->nodes[index];
        // A line the tree could not reach is not carried over (about:log said why it was not
        // used); a second tab strip and the like are, as written.
        if (!node->placed)
            continue;
        LayoutLine *line = &layout->lines[layout->count++];
        line->id = node->id;
        line->parent = node->parent;
        line->kind = node->kind;
        line->fraction = node->fraction;
        line->pixels = node->pixels;
        line->source = node->source_name;
        line->tab = node->kind == PANEL_STACK && node->shown >= 0 ? tree->nodes[node->shown].id : node->tab;
    }
    layout->next_id = panel_largest_id(config) + 1;
}

static int32_t line_find(const Layout *layout, uint32_t id)
{
    for (uint32_t index = 0; index < layout->count; index++) {
        if (layout->lines[index].id == id)
            return (int32_t)index;
    }
    return -1;
}

static uint32_t line_children(const Layout *layout, uint32_t id, int32_t *children, uint32_t capacity)
{
    uint32_t count = 0;
    for (uint32_t index = 0; index < layout->count; index++) {
        if (layout->lines[index].parent == id && id != 0 && count < capacity)
            children[count++] = (int32_t)index;
    }
    return count;
}

static int line_insert(Layout *layout, uint32_t at, const LayoutLine *line)
{
    if (layout->count == PANEL_LINES)
        return -1;
    if (at > layout->count)
        at = layout->count;
    memmove(&layout->lines[at + 1], &layout->lines[at], (layout->count - at) * sizeof layout->lines[0]);
    layout->lines[at] = *line;
    layout->count++;
    return 0;
}

static void line_remove(Layout *layout, uint32_t at)
{
    memmove(&layout->lines[at], &layout->lines[at + 1], (layout->count - at - 1) * sizeof layout->lines[0]);
    layout->count--;
}

static int line_is_under(const Layout *layout, uint32_t id, uint32_t ancestor)
{
    for (uint32_t depth = 0; id != 0 && depth < PANEL_LINES; depth++) {
        if (id == ancestor)
            return 1;
        int32_t at = line_find(layout, id);
        if (at < 0)
            return 0;
        id = layout->lines[at].parent;
    }
    return 0;
}

// A split that ends up straight inside a split of its own axis (a column in a column, after a
// collapse) gives its children to the parent in its place, when that is exact: its shares sum
// to 1 and it has no floor, so each child's share times the split's is what it had. This is
// what lets closing a second page give back the shipped column itself, not a column holding
// a column.
static void flatten(Layout *layout, uint32_t id)
{
    int32_t at = line_find(layout, id);
    if (at < 0)
        return;
    LayoutLine split = layout->lines[at];
    int32_t parent = line_find(layout, split.parent);
    if (!is_split(split.kind) || parent < 0 || layout->lines[parent].kind != split.kind || split.fraction <= 0 || split.pixels > 0)
        return;
    int32_t children[PANEL_LINES];
    uint32_t count = line_children(layout, id, children, PANEL_LINES);
    float sum = 0;
    for (uint32_t index = 0; index < count; index++)
        sum += layout->lines[children[index]].fraction;
    if (count == 0 || sum < 0.999f || sum > 1.001f)
        return;
    LayoutLine moved[PANEL_LINES];
    for (uint32_t index = 0; index < count; index++) {
        moved[index] = layout->lines[children[index]];
        moved[index].parent = split.parent;
        if (moved[index].fraction > 0)
            moved[index].fraction *= split.fraction;
    }
    // Out from the end so the earlier indices stay right, then in at the split's place in order.
    for (uint32_t index = count; index > 0; index--)
        line_remove(layout, (uint32_t)children[index - 1]);
    at = line_find(layout, id);
    line_remove(layout, (uint32_t)at);
    for (uint32_t index = 0; index < count; index++)
        line_insert(layout, (uint32_t)at + index, &moved[index]);
}

// A split or stack with no children left goes; one with a single child gives that child its
// place (parent, size, position in the file). The child keeps its own id, so a view keeps its
// scroll and expansion. Climbs while it removes.
static void collapse(Layout *layout, uint32_t id)
{
    for (uint32_t depth = 0; id != 0 && depth < PANEL_LINES; depth++) {
        int32_t at = line_find(layout, id);
        if (at < 0)
            return;
        LayoutLine split = layout->lines[at];
        if (!is_split(split.kind) && split.kind != PANEL_STACK)
            return;
        int32_t children[PANEL_LINES];
        uint32_t count = line_children(layout, id, children, PANEL_LINES);
        if (count > 1)
            return;
        if (count == 1) {
            LayoutLine child = layout->lines[children[0]];
            line_remove(layout, (uint32_t)children[0]);
            at = line_find(layout, id);
            child.parent = split.parent;
            child.fraction = split.fraction;
            child.pixels = split.pixels;
            layout->lines[at] = child;
            flatten(layout, child.id);
            return;
        }
        line_remove(layout, (uint32_t)at);
        id = split.parent;
    }
}

// Takes the node's line out of the layout (its descendants stay under it) and collapses what
// that leaves behind. *line gets the line.
static void detach(Layout *layout, uint32_t id, LayoutLine *line)
{
    int32_t at = line_find(layout, id);
    *line = layout->lines[at];
    line_remove(layout, (uint32_t)at);
    collapse(layout, line->parent);
}

static uint32_t root_id(const Layout *layout)
{
    for (uint32_t index = 0; index < layout->count; index++) {
        if (layout->lines[index].parent == 0)
            return layout->lines[index].id;
    }
    return 0;
}

static void line_text(const LayoutLine *line, char *text, size_t capacity)
{
    char size[48];
    size_text(line->fraction, line->pixels, size, sizeof size);
    if (line->kind == PANEL_VIEW && line->tab)
        snprintf(text, capacity, "%u view %s %s %u", line->parent, size, line->source, line->tab);
    else if (line->kind == PANEL_VIEW)
        snprintf(text, capacity, "%u view %s %s active", line->parent, size, line->source);
    else if (line->kind == PANEL_STACK && line->tab)
        snprintf(text, capacity, "%u stack %s %u", line->parent, size, line->tab);
    else
        snprintf(text, capacity, "%u %s %s", line->parent, kind_word(line->kind), size);
}

// Whether the subtrees at a (in layout) and b (a shipped node of tree) are the same layout:
// kinds, sizes, sources and children in order; ids are not compared.
static int same_as_shipped(const Layout *layout, uint32_t a, const PanelTree *tree, int32_t b, uint32_t depth)
{
    int32_t at = line_find(layout, a);
    if (at < 0 || b < 0 || depth > 16)
        return 0;
    const LayoutLine *line = &layout->lines[at];
    const PanelNode *node = &tree->nodes[b];
    if (line->kind != node->kind || line->fraction != node->fraction || line->pixels != node->pixels || line->tab != node->tab ||
        strcmp(line->source ? line->source : "", node->source_name) != 0)
        return 0;
    int32_t children[PANEL_LINES];
    uint32_t count = line_children(layout, a, children, PANEL_LINES);
    int32_t child = node->first_child;
    for (uint32_t index = 0; index < count; index++) {
        if (child < 0 || !same_as_shipped(layout, layout->lines[children[index]].id, tree, child, depth + 1))
            return 0;
        child = tree->nodes[child].next_sibling;
    }
    return child < 0;
}

// Writes layout as the user's whole layout (or no lines, when it is the shipped one): one
// config generation, saved unless a drag is under way.
static int layout_write(Browser *browser, const Layout *layout, int save)
{
    PanelTree shipped;
    float width = browser->panel_area_width > 0 ? browser->panel_area_width : 1000;
    float height = browser->panel_area_height > 0 ? browser->panel_area_height : 1000;
    int is_shipped = build_tree(browser->config, browser->panel_frame, width, height, 1, LINES_SHIPPED, &shipped) &&
                     same_as_shipped(layout, root_id(layout), &shipped, shipped.root, 0);
    ConfigTree *tree = browser->config;
    config_tree_hold(tree);
    for (uint32_t index = 0; tree && index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (!is_layout(entry) || entry->shipped)
            continue;
        ConfigTree *next = config_tree_edit(tree, entry, 1, browser->config_generation++);
        config_tree_release(tree);
        tree = next;
        index = (uint32_t)-1;  // the entries moved: look again from the start
    }
    for (uint32_t index = 0; tree && !is_shipped && index < layout->count; index++) {
        char value[200];
        line_text(&layout->lines[index], value, sizeof value);
        ConfigEntry entry;
        memset(&entry, 0, sizeof entry);
        entry.key = CONFIG_LAYOUT;
        entry.scope = CONFIG_SCOPE_PANEL;
        entry.tab = layout->lines[index].id;
        entry.value = value;
        ConfigTree *next = config_tree_edit(tree, &entry, 0, browser->config_generation++);
        config_tree_release(tree);
        tree = next;
    }
    if (!tree)
        return -1;
    browser_config_install(browser, tree, save);
    browser->panels_dirty = 1;
    return 0;
}

// The layout to edit: the tree as shown. A tree that fell back starts from the shipped lines
// (the user's broken ones are replaced by the edit).
static int edit_begin(Browser *browser, PanelTree *tree, Layout *layout, char *error, size_t error_capacity)
{
    current_tree(browser, tree);
    if (tree->root < 0 || tree->page < 0) {
        snprintf(error, error_capacity, "there is no layout to edit");
        return -1;
    }
    layout_from_tree(browser->config, tree, layout);
    return 0;
}

static const PanelNode *target_node(Browser *browser, const PanelTree *tree, uint32_t id, char *error, size_t error_capacity)
{
    int32_t index = id ? node_index(tree, id) : focused_node(browser, tree, browser->panel_area_width > 0 ? browser->panel_console_shown : 1);
    if (index < 0 || !tree->nodes[index].placed) {
        snprintf(error, error_capacity, "no such panel: %u", id);
        return NULL;
    }
    return &tree->nodes[index];
}

static const char *piece_name(uint8_t kind)
{
    return kind == PANEL_TABS ? "the tab strip" : kind == PANEL_TOOLBAR ? "the toolbar" : kind == PANEL_CONSOLE ? "the console" : "a split";
}

// A page with the URL field of its own: a column (split-y) holding a toolbar and the page.
// Returns the column's line (its children are inserted after position at).
static int add_page_column(Layout *layout, uint32_t parent, float fraction, uint32_t at, uint32_t *page_id)
{
    LayoutLine column = {layout->next_id++, parent, PANEL_SPLIT_Y, fraction, 0, "", 0};
    LayoutLine toolbar = {layout->next_id++, column.id, PANEL_TOOLBAR, 0, CHROME_TOOLBAR_HEIGHT, "", 0};
    LayoutLine page = {layout->next_id++, column.id, PANEL_PAGE, 1, 0, "", 0};
    *page_id = page.id;
    if (line_insert(layout, at, &column) != 0 || line_insert(layout, at + 1, &toolbar) != 0 || line_insert(layout, at + 2, &page) != 0)
        return -1;
    return 0;
}

int panels_split(Browser *browser, uint32_t id, int side, const char *split_with, char *error, size_t error_capacity)
{
    PanelTree tree;
    Layout layout;
    if (edit_begin(browser, &tree, &layout, error, error_capacity) != 0)
        return -1;
    const PanelNode *node = target_node(browser, &tree, id, error, error_capacity);
    if (!node)
        return -1;
    // A view in a stack splits the stack: the new panel goes beside the whole stack.
    int32_t parent_index = node_index(&tree, node->parent);
    if (node->kind == PANEL_VIEW && parent_index >= 0 && tree.nodes[parent_index].kind == PANEL_STACK)
        node = &tree.nodes[parent_index];
    if (node->kind != PANEL_PAGE && node->kind != PANEL_VIEW && node->kind != PANEL_STACK) {
        snprintf(error, error_capacity, "panel %u is %s: split a page or a view", node->id, piece_name(node->kind));
        return -1;
    }
    int across = side == PANEL_SIDE_RIGHT;  // the new panel to the right; else below
    float extent = across ? node->width : node->height;
    if (extent < 2 * PANEL_MINIMUM_SIZE) {
        snprintf(error, error_capacity, "panel %u is %.0f px %s; a split needs %.0f", node->id, (double)extent, across ? "wide" : "tall",
                 (double)(2 * PANEL_MINIMUM_SIZE));
        return -1;
    }
    // What goes in the new half: a page when asked or when a page is split; else a view of the
    // named source, or of the same source as the view split.
    int new_page = strcmp(split_with, "page") == 0 || (split_with[0] == 0 && node->kind == PANEL_PAGE);
    const char *source = split_with;
    uint32_t source_tab = 0;
    if (!new_page && source[0] == 0) {
        const PanelNode *shown = node->kind == PANEL_STACK && node->shown >= 0 ? &tree.nodes[node->shown] : node;
        source = shown->source_name;
        source_tab = shown->tab;
    }
    if (!new_page && source_find(source, strlen(source)) < 0) {
        snprintf(error, error_capacity, "no source '%.60s' (about:about lists them)", source);
        return -1;
    }
    if (new_page && tree.page_count >= PANEL_PAGES) {
        snprintf(error, error_capacity, "%u pages are open; that is the most a layout holds", PANEL_PAGES);
        return -1;
    }
    uint8_t axis = across ? PANEL_SPLIT_X : PANEL_SPLIT_Y;
    int32_t at = line_find(&layout, node->id);
    if (new_page && node->kind == PANEL_PAGE && across) {
        // A page beside a page: each keeps its URL field over it. The split page's toolbar, when it
        // shares the page's column, goes with it into a column of their own, and that is what is split.
        int32_t toolbar = toolbar_of(&tree, node_index(&tree, node->id));
        int32_t column = line_find(&layout, node->parent);
        int32_t toolbar_at = toolbar >= 0 ? line_find(&layout, tree.nodes[toolbar].id) : -1;
        if (toolbar_at >= 0 && column >= 0 && layout.lines[column].kind == PANEL_SPLIT_Y && layout.lines[toolbar_at].parent == node->parent) {
            LayoutLine group = {layout.next_id++, node->parent, PANEL_SPLIT_Y, layout.lines[at].fraction, layout.lines[at].pixels, "", 0};
            uint32_t group_at = (uint32_t)(toolbar_at < at ? toolbar_at : at);
            if (line_insert(&layout, group_at, &group) != 0) {
                snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
                return -1;
            }
            at = line_find(&layout, node->id);
            toolbar_at = line_find(&layout, tree.nodes[toolbar].id);
            layout.lines[toolbar_at].parent = group.id;
            layout.lines[at].parent = group.id;
            layout.lines[at].fraction = 1;
            layout.lines[at].pixels = 0;
            at = line_find(&layout, group.id);
        }
    }
    LayoutLine *target = &layout.lines[at];
    int32_t parent = line_find(&layout, target->parent);
    float half = target->fraction > 0 ? target->fraction / 2 : 0.5f;
    uint32_t insert_at = (uint32_t)at + 1;
    uint32_t new_parent = target->parent;
    if (parent >= 0 && layout.lines[parent].kind == axis) {
        // Already in a row (column) along that axis: one more sibling, the split one's share halved.
        if (target->fraction > 0)
            target->fraction = half;
    } else {
        LayoutLine split = {layout.next_id++, target->parent, axis, target->fraction, target->pixels, "", 0};
        target->parent = split.id;
        target->fraction = 0.5f;
        target->pixels = 0;
        half = 0.5f;
        if (line_insert(&layout, (uint32_t)at, &split) != 0) {
            snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
            return -1;
        }
        insert_at = (uint32_t)at + 2;
        new_parent = split.id;
    }
    uint32_t focus = 0;
    if (new_page) {
        if (add_page_column(&layout, new_parent, half, insert_at, &focus) != 0) {
            snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
            return -1;
        }
    } else {
        LayoutLine view = {layout.next_id++, new_parent, PANEL_VIEW, half, 0, source, source_tab};
        focus = view.id;
        if (line_insert(&layout, insert_at, &view) != 0) {
            snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
            return -1;
        }
    }
    // The page split shows the same address in a tab of its own, and is where the keyboard goes.
    BrowserTab *active = browser_active(browser);
    HistoryEntry *entry = active ? tab_current(active) : NULL;
    char *url = NULL;
    if (new_page && entry && entry->url) {
        size_t length = strlen(entry->url);
        url = arena_push(browser->scratch, length + 1);
        if (url)
            memcpy(url, entry->url, length + 1);
    }
    if (layout_write(browser, &layout, 1) != 0) {
        snprintf(error, error_capacity, "the layout could not be written");
        return -1;
    }
    browser->panel_focus = focus;
    if (new_page) {
        browser_open_tab(browser);
        BrowserTab *opened = browser_active(browser);
        for (uint32_t slot = 0; slot < PANEL_PAGES && opened; slot++) {
            if (browser->page_panels[slot] == 0) {
                browser->page_panels[slot] = focus;
                browser->page_tabs[slot] = opened->id;
                break;
            }
        }
        browser->panel_live_page = focus;
        if (opened && url)
            load_navigate(browser, opened, url, NAVIGATE_NEW, NULL, 0);
        browser_mark_chrome(browser);
    }
    return 0;
}

// The newest view: the one with the largest id.
static int32_t newest_view(const PanelTree *tree)
{
    int32_t newest = -1;
    for (uint32_t index = 0; index < tree->count; index++) {
        if (tree->nodes[index].kind == PANEL_VIEW && tree->nodes[index].placed && (newest < 0 || tree->nodes[index].id > tree->nodes[newest].id))
            newest = (int32_t)index;
    }
    return newest;
}

int panels_close_checked(Browser *browser, uint32_t id, char *error, size_t error_capacity)
{
    PanelTree tree;
    Layout layout;
    if (edit_begin(browser, &tree, &layout, error, error_capacity) != 0)
        return -1;
    const PanelNode *node = NULL;
    if (id) {
        node = target_node(browser, &tree, id, error, error_capacity);
        if (!node)
            return -1;
    } else {
        // No id: the focused panel when it can close, else the newest view (panel.close's #104
        // meaning).
        int32_t focused = focused_node(browser, &tree, browser->panel_area_width > 0 ? browser->panel_console_shown : 1);
        const PanelNode *candidate = focused >= 0 ? &tree.nodes[focused] : NULL;
        if (candidate && (candidate->kind == PANEL_VIEW || (candidate->kind == PANEL_PAGE && tree.page_count > 1)))
            node = candidate;
        if (!node) {
            int32_t newest = newest_view(&tree);
            node = newest >= 0 ? &tree.nodes[newest] : NULL;
        }
        if (!node) {
            snprintf(error, error_capacity, "no panel is open");
            return -1;
        }
    }
    if (node->kind == PANEL_PAGE && tree.page_count < 2) {
        snprintf(error, error_capacity, "panel %u is the only page; it does not close (panel.reset brings the default layout back)", node->id);
        return -1;
    }
    if (node->kind != PANEL_PAGE && node->kind != PANEL_VIEW) {
        snprintf(error, error_capacity, "panel %u is %s: it moves (panel.move.*) but does not close; panel.reset brings the default back", node->id,
                 node->kind == PANEL_STACK ? "a stack" : piece_name(node->kind));
        return -1;
    }
    LayoutLine line;
    // A page takes its own toolbar with it (one no other page uses).
    int32_t toolbar = node->kind == PANEL_PAGE ? toolbar_of(&tree, node_index(&tree, node->id)) : -1;
    uint32_t toolbar_id = toolbar >= 0 ? tree.nodes[toolbar].id : 0;
    detach(&layout, node->id, &line);
    if (toolbar_id && line_find(&layout, toolbar_id) >= 0) {
        LayoutLine toolbar_line;
        detach(&layout, toolbar_id, &toolbar_line);
    }
    if (layout_write(browser, &layout, 1) != 0) {
        snprintf(error, error_capacity, "the layout could not be written");
        return -1;
    }
    if (browser->panel_focus == node->id)
        browser->panel_focus = 0;
    return 0;
}

int panels_close(Browser *browser, uint32_t id)
{
    char error[200];
    return panels_close_checked(browser, id, error, sizeof error);
}

// The size a node takes when it is moved to a side: what it is along the new axis.
static void moved_size(LayoutLine *line, int across)
{
    line->pixels = 0;
    line->fraction = 0;
    switch (line->kind) {
    case PANEL_TABS:
        line->pixels = across ? CHROME_TAB_WIDTH : CHROME_TAB_STRIP_HEIGHT;
        break;
    case PANEL_TOOLBAR:
        line->pixels = CHROME_TOOLBAR_HEIGHT;
        break;
    case PANEL_CONSOLE:
        line->fraction = across ? 0.35f : 0.4f;
        line->pixels = across ? 240 : 140;
        break;
    case PANEL_VIEW:
    case PANEL_STACK:
        line->fraction = 0.3f;
        break;
    default:
        line->fraction = 0.5f;
        break;
    }
}

int panels_move(Browser *browser, uint32_t id, int side, uint32_t target, char *error, size_t error_capacity)
{
    PanelTree tree;
    Layout layout;
    if (edit_begin(browser, &tree, &layout, error, error_capacity) != 0)
        return -1;
    const PanelNode *node = target_node(browser, &tree, id, error, error_capacity);
    if (!node)
        return -1;
    id = node->id;
    if (node->parent == 0) {
        snprintf(error, error_capacity, "panel %u is the root: there is nothing to move it beside", id);
        return -1;
    }
    int across = side == PANEL_SIDE_LEFT || side == PANEL_SIDE_RIGHT;
    if (node->kind == PANEL_TOOLBAR && across) {
        snprintf(error, error_capacity, "the toolbar goes above or below (panel.move.up, panel.move.down), not beside");
        return -1;
    }
    if (target && line_find(&layout, target) < 0) {
        snprintf(error, error_capacity, "no panel %u", target);
        return -1;
    }
    if (target && line_is_under(&layout, target, id)) {
        snprintf(error, error_capacity, "panel %u is inside panel %u", target, id);
        return -1;
    }
    if (side == PANEL_SIDE_INTO) {
        if (node->kind != PANEL_VIEW) {
            snprintf(error, error_capacity, "only a view goes into a stack; panel %u is a %s", id, kind_word(node->kind));
            return -1;
        }
        int32_t at = line_find(&layout, target);
        if (!target || at < 0 || (layout.lines[at].kind != PANEL_VIEW && layout.lines[at].kind != PANEL_STACK)) {
            snprintf(error, error_capacity, "panel.move.into wants a view or a stack to go into");
            return -1;
        }
        // Into a view that is itself stacked: into its stack.
        int32_t stack_at = line_find(&layout, layout.lines[at].parent);
        if (layout.lines[at].kind == PANEL_VIEW && stack_at >= 0 && layout.lines[stack_at].kind == PANEL_STACK)
            target = layout.lines[stack_at].id;
        if (node->parent == target) {
            snprintf(error, error_capacity, "panel %u is in that stack already", id);
            return -1;
        }
    }
    LayoutLine line;
    detach(&layout, id, &line);
    int32_t anchor_at = target ? line_find(&layout, target) : line_find(&layout, root_id(&layout));
    if (anchor_at < 0) {
        snprintf(error, error_capacity, "panel %u went away when panel %u left its place", target, id);
        return -1;
    }
    LayoutLine *anchor = &layout.lines[anchor_at];
    if (side == PANEL_SIDE_INTO) {
        line.fraction = 1;
        line.pixels = 0;
        if (anchor->kind == PANEL_VIEW) {
            LayoutLine stack = {layout.next_id++, anchor->parent, PANEL_STACK, anchor->fraction, anchor->pixels, "", 0};
            anchor->parent = stack.id;
            anchor->fraction = 1;
            anchor->pixels = 0;
            if (line_insert(&layout, (uint32_t)anchor_at, &stack) != 0) {
                snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
                return -1;
            }
            anchor_at = line_find(&layout, stack.id);
            anchor = &layout.lines[anchor_at];
        }
        anchor->tab = id;
        line.parent = anchor->id;
        line_insert(&layout, layout.count, &line);
    } else {
        uint8_t axis = across ? PANEL_SPLIT_X : PANEL_SPLIT_Y;
        int first = side == PANEL_SIDE_LEFT || side == PANEL_SIDE_UP;
        moved_size(&line, across);
        int32_t anchor_parent = line_find(&layout, anchor->parent);
        if (anchor->parent == 0 && anchor->kind == axis) {
            // The window's own row (column): first or last child of the root.
            line.parent = anchor->id;
            int32_t children[PANEL_LINES];
            uint32_t count = line_children(&layout, anchor->id, children, PANEL_LINES);
            uint32_t at = first && count > 0 ? (uint32_t)children[0] : layout.count;
            line_insert(&layout, at, &line);
        } else if (target && anchor_parent >= 0 && layout.lines[anchor_parent].kind == axis) {
            // Beside a panel that is already in a row along that axis: a sibling next to it.
            line.parent = anchor->parent;
            line_insert(&layout, first ? (uint32_t)anchor_at : (uint32_t)anchor_at + 1, &line);
        } else {
            // A new split in the anchor's place holding the two.
            LayoutLine split = {layout.next_id++, anchor->parent, axis, anchor->fraction, anchor->pixels, "", 0};
            if (split.parent == 0) {
                split.fraction = 1;
                split.pixels = 0;
            }
            anchor->parent = split.id;
            // What was there keeps the rest: a moved share is a share of the whole split.
            anchor->fraction = line.fraction > 0 && line.fraction < 1 ? 1 - line.fraction : 1;
            anchor->pixels = 0;
            if (line_insert(&layout, (uint32_t)anchor_at, &split) != 0) {
                snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
                return -1;
            }
            line.parent = split.id;
            line_insert(&layout, first ? (uint32_t)anchor_at + 1 : layout.count, &line);
        }
    }
    if (layout_write(browser, &layout, 1) != 0) {
        snprintf(error, error_capacity, "the layout could not be written");
        return -1;
    }
    return 0;
}

// The nearest focusable leaf on that side of the focused one: the smallest gap, panels that
// overlap it across the axis first.
int panels_focus_toward(Browser *browser, int side)
{
    PanelTree tree;
    current_tree(browser, &tree);
    if (tree.root < 0)
        return -1;
    int area_flags = browser->panel_area_width > 0 ? browser->panel_console_shown : 1;
    bind_pages(browser, &tree);
    int32_t from = focused_node(browser, &tree, area_flags);
    if (from < 0)
        return -1;
    const PanelNode *focused = &tree.nodes[from];
    int32_t best = -1;
    float best_score = 0;
    for (uint32_t index = 0; index < tree.count; index++) {
        const PanelNode *node = &tree.nodes[index];
        if ((int32_t)index == from || !focusable(node, area_flags))
            continue;
        float gap;
        float overlap;
        if (side == PANEL_SIDE_LEFT || side == PANEL_SIDE_RIGHT) {
            gap = side == PANEL_SIDE_RIGHT ? node->x - (focused->x + focused->width) : focused->x - (node->x + node->width);
            float top = node->y > focused->y ? node->y : focused->y;
            float bottom = node->y + node->height < focused->y + focused->height ? node->y + node->height : focused->y + focused->height;
            overlap = bottom - top;
        } else {
            gap = side == PANEL_SIDE_DOWN ? node->y - (focused->y + focused->height) : focused->y - (node->y + node->height);
            float left = node->x > focused->x ? node->x : focused->x;
            float right = node->x + node->width < focused->x + focused->width ? node->x + node->width : focused->x + focused->width;
            overlap = right - left;
        }
        if (gap < -1)
            continue;  // not on that side
        float score = gap + (overlap > 0 ? 0 : 100000) - (overlap > 0 ? overlap * 0.001f : 0);
        if (best < 0 || score < best_score) {
            best = (int32_t)index;
            best_score = score;
        }
    }
    if (best < 0)
        return -1;
    char error[160];
    return panels_focus(browser, tree.nodes[best].id, error, sizeof error);
}

int panels_focus(Browser *browser, uint32_t id, char *error, size_t error_capacity)
{
    PanelTree tree;
    current_tree(browser, &tree);
    int32_t index = tree.root >= 0 ? node_index(&tree, id) : -1;
    int area_flags = browser->panel_area_width > 0 ? browser->panel_console_shown : 1;
    if (index < 0 || !focusable(&tree.nodes[index], area_flags)) {
        snprintf(error, error_capacity, "panel %u cannot take the keyboard (a page, a view, the toolbar or an open console can)", id);
        return -1;
    }
    bind_pages(browser, &tree);
    browser->panel_focus = id;
    browser->panels_dirty = 1;
    browser->panels_layout_dirty = 1;
    // A page's toolbar is that page's too: going into either makes the page live.
    const PanelNode *node = &tree.nodes[index];
    int32_t page = node->kind == PANEL_PAGE ? index : node->kind == PANEL_TOOLBAR ? node->shown : -1;
    if (page >= 0 && tree.nodes[page].id != browser->panel_live_page)
        go_to_page(browser, tree.nodes[page].id);
    return 0;
}

void panels_reset(Browser *browser)
{
    ConfigTree *tree = browser->config;
    config_tree_hold(tree);
    for (uint32_t index = 0; tree && index < tree->count; index++) {
        const ConfigEntry *entry = &tree->entries[index];
        if (!is_layout(entry) || entry->shipped)
            continue;
        ConfigTree *next = config_tree_edit(tree, entry, 1, browser->config_generation++);
        config_tree_release(tree);
        tree = next;
        index = (uint32_t)-1;
    }
    if (tree)
        browser_config_install(browser, tree, 1);
    browser->panel_focus = 0;
    browser->panels_dirty = 1;
}

// A seam dragged to (x, y): the two children beside it get the extents the pointer gives them,
// each at least PANEL_MINIMUM_SIZE (or its floor). A share pair keeps its sum (the other shares
// do not move); a fixed child gets its new px.
static void drag(Browser *browser, const PanelInput *input)
{
    PanelTree tree;
    Layout layout;
    char error[160];
    if (edit_begin(browser, &tree, &layout, error, sizeof error) != 0)
        return;
    int32_t split = node_index(&tree, input->panel);
    int32_t before = node_index(&tree, (uint32_t)input->delta);
    if (split < 0 || before < 0 || tree.nodes[before].parent != input->panel || !is_split(tree.nodes[split].kind))
        return;
    int area_flags = browser->panel_area_width > 0 ? browser->panel_console_shown : 1;
    int32_t after = tree.nodes[before].next_sibling;
    while (after >= 0 && (is_hidden(&tree.nodes[after], area_flags)))
        after = tree.nodes[after].next_sibling;
    if (after < 0)
        return;
    const PanelNode *first = &tree.nodes[before];
    const PanelNode *second = &tree.nodes[after];
    int across = tree.nodes[split].kind == PANEL_SPLIT_X;
    float start = across ? first->x : first->y;
    float end = across ? second->x + second->width : second->y + second->height;
    float at = across ? input->x : input->y;
    float total = end - start;
    float first_minimum = first->fraction > 0 && first->pixels > PANEL_MINIMUM_SIZE ? first->pixels : PANEL_MINIMUM_SIZE;
    float second_minimum = second->fraction > 0 && second->pixels > PANEL_MINIMUM_SIZE ? second->pixels : PANEL_MINIMUM_SIZE;
    if (total < first_minimum + second_minimum)
        return;
    float first_extent = at - start;
    if (first_extent < first_minimum)
        first_extent = first_minimum;
    if (total - first_extent < second_minimum)
        first_extent = total - second_minimum;
    float second_extent = total - first_extent;
    LayoutLine *a = &layout.lines[line_find(&layout, first->id)];
    LayoutLine *b = &layout.lines[line_find(&layout, second->id)];
    if (a->fraction > 0 && b->fraction > 0) {
        float sum = a->fraction + b->fraction;
        float share = roundf(sum * first_extent / total * 10000) / 10000;
        float rest = roundf((sum - share) * 10000) / 10000;
        a->fraction = share < 0.0001f ? 0.0001f : share > 1 ? 1 : share;
        b->fraction = rest < 0.0001f ? 0.0001f : rest > 1 ? 1 : rest;
    } else {
        if (a->fraction <= 0)
            a->pixels = roundf(first_extent);
        if (b->fraction <= 0)
            b->pixels = roundf(second_extent);
    }
    browser->panel_dragging = input->kind == PANEL_INPUT_DRAG;
    layout_write(browser, &layout, !browser->panel_dragging);
}

// ---- input -----------------------------------------------------------------------------------------

void panels_input(Browser *browser, const PanelInput *input)
{
    char error[200];
    if (input->kind == PANEL_INPUT_CLOSE) {
        panels_close_checked(browser, input->panel, error, sizeof error);
        return;
    }
    if (input->kind == PANEL_INPUT_FOCUS) {
        panels_focus(browser, input->panel, error, sizeof error);
        return;
    }
    if (input->kind == PANEL_INPUT_DRAG || input->kind == PANEL_INPUT_DRAG_END) {
        drag(browser, input);
        return;
    }
    PanelTree tree;
    current_tree(browser, &tree);
    int32_t index = tree.root >= 0 ? node_index(&tree, input->panel) : -1;
    if (index < 0 || tree.nodes[index].kind != PANEL_VIEW)
        return;
    const PanelNode *node = &tree.nodes[index];
    PanelState *state = panel_state(browser->panel_states, node->id, browser->panel_refreshes);
    if (input->kind == PANEL_INPUT_WHEEL) {
        int64_t first = (int64_t)state->first_row + input->delta;
        state->first_row = first > 0 ? (uint32_t)first : 0;
        browser->panels_dirty = 1;
        return;
    }
    if (input->kind != PANEL_INPUT_CLICK)
        return;
    // A click puts the keyboard in the view.
    if (browser->panel_focus != node->id) {
        browser->panel_focus = node->id;
        browser->panels_dirty = 1;
    }
    int32_t parent = node_index(&tree, node->parent);
    if (input->y < PANEL_HEADER_HEIGHT && parent >= 0 && tree.nodes[parent].kind == PANEL_STACK) {
        // A stack's header: the cell under the click is the tab to show (table_write_list's cells).
        uint32_t count = 0;
        for (int32_t child = tree.nodes[parent].first_child; child >= 0; child = tree.nodes[child].next_sibling)
            count++;
        float cell = count > 0 ? (node->width - 20) / (float)count : 0;
        uint32_t chosen = cell > 0 && input->x >= 0 ? (uint32_t)(input->x / cell) : count;
        int32_t child = tree.nodes[parent].first_child;
        for (uint32_t position = 0; child >= 0 && position < chosen; position++)
            child = tree.nodes[child].next_sibling;
        if (child < 0 || child == index)
            return;
        Layout layout;
        layout_from_tree(browser->config, &tree, &layout);
        int32_t at = line_find(&layout, tree.nodes[parent].id);
        if (at < 0)
            return;
        layout.lines[at].tab = tree.nodes[child].id;
        browser->panel_focus = tree.nodes[child].id;
        layout_write(browser, &layout, 1);
        return;
    }
    if (input->y < PANEL_HEADER_HEIGHT)
        return;
    // The row under the click: the same walk with a window of one row there. Its key is what
    // the toggle keeps, so the row stays open when the rows above it change.
    uint32_t row = state->first_row + (uint32_t)((input->y - PANEL_HEADER_HEIGHT) / PANEL_ROW_HEIGHT);
    RowSink sink;
    view_rows(browser, node, state, row, 1, &sink);
    if (sink.count == 1 && (sink.rows[0].flags & ROW_HAS_CHILDREN)) {
        panel_state_toggle(state, sink.rows[0].key);
        browser->panels_dirty = 1;
    }
}

// ---- panel.add ----------------------------------------------------------------------------------------

// #104's panel.add, as an edit: the first view goes right of the live page (0.68 / 0.32); the
// next ones stack under the newest view in a column.
uint32_t panels_add(Browser *browser, const char *source, uint32_t tab, char *error, size_t error_capacity)
{
    if (source_find(source, strlen(source)) < 0) {
        snprintf(error, error_capacity, "no source '%.60s' (about:about lists them)", source);
        return 0;
    }
    PanelTree tree;
    Layout layout;
    if (edit_begin(browser, &tree, &layout, error, error_capacity) != 0)
        return 0;
    int32_t newest = newest_view(&tree);
    uint32_t id = layout.next_id;
    if (newest < 0) {
        bind_pages(browser, &tree);
        int32_t page = browser->panel_live_page ? node_index(&tree, browser->panel_live_page) : tree.page;
        if (page < 0)
            page = tree.page;
        int32_t at = line_find(&layout, tree.nodes[page].id);
        LayoutLine *line = &layout.lines[at];
        LayoutLine split = {layout.next_id++, line->parent, PANEL_SPLIT_X, line->fraction, line->pixels, "", 0};
        line->parent = split.id;
        line->fraction = 0.68f;
        line->pixels = 0;
        LayoutLine view = {layout.next_id++, split.id, PANEL_VIEW, 0.32f, 0, source, tab};
        id = view.id;
        if (line_insert(&layout, (uint32_t)at, &split) != 0 || line_insert(&layout, (uint32_t)at + 2, &view) != 0) {
            snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
            return 0;
        }
    } else {
        const PanelNode *old = &tree.nodes[newest];
        int32_t at = line_find(&layout, old->id);
        int32_t column = line_find(&layout, old->parent);
        if (column >= 0 && layout.lines[column].kind == PANEL_SPLIT_Y) {
            // Another row in the column: the same size as the newest, so the column divides evenly.
            LayoutLine view = {layout.next_id++, old->parent, PANEL_VIEW, layout.lines[at].fraction, layout.lines[at].pixels, source, tab};
            id = view.id;
            if (line_insert(&layout, (uint32_t)at + 1, &view) != 0) {
                snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
                return 0;
            }
        } else {
            // The newest view sits straight beside something: a column in its place holds it and the new one.
            LayoutLine *line = &layout.lines[at];
            LayoutLine split = {layout.next_id++, line->parent, PANEL_SPLIT_Y, line->fraction, line->pixels, "", 0};
            line->parent = split.id;
            line->fraction = 0.5f;
            line->pixels = 0;
            LayoutLine view = {layout.next_id++, split.id, PANEL_VIEW, 0.5f, 0, source, tab};
            id = view.id;
            if (line_insert(&layout, (uint32_t)at, &split) != 0 || line_insert(&layout, (uint32_t)at + 2, &view) != 0) {
                snprintf(error, error_capacity, "the layout is full (%u panels)", PANEL_LINES);
                return 0;
            }
        }
    }
    if (layout_write(browser, &layout, 1) != 0) {
        snprintf(error, error_capacity, "the layout could not be written");
        return 0;
    }
    return id;
}
