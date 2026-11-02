// Panels (#104): the panel tree derived from config each refresh, per-panel state, and the
// refresh that turns each view's rows into a display list for the skin. NOTES.md "#104".
//
// Nothing here owns a panel. A panel is a config line (its place, its source, its tab) and a
// PanelState slot (its scroll and expansion) found by its id; the tree, the rows and the lists
// live in Browser.panel_frame for one refresh. So a closed tab, a removed line or a source name a
// later build dropped are lookups that find nothing: a "gone" row, never a dangling read.
#include <stdio.h>
#include <string.h>

#include "browser_internal.h"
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

// Whether a node takes no room: a closed console, or a second page or chrome piece (its
// siblings get its extent).
static int is_hidden(const PanelNode *node, int console_open)
{
    return node->duplicate || (node->kind == PANEL_CONSOLE && !console_open);
}

// Walks the tree from the root as place() will and names the page and each chrome piece: the
// first one met wins and any later one of the same kind is a duplicate that takes no room. One
// URL field, one page.
static void claim(PanelTree *tree, int32_t index, uint32_t depth)
{
    PanelNode *node = &tree->nodes[index];
    int32_t *first = node->kind == PANEL_PAGE      ? &tree->page
                     : node->kind == PANEL_TABS    ? &tree->tabs
                     : node->kind == PANEL_TOOLBAR ? &tree->toolbar
                     : node->kind == PANEL_CONSOLE ? &tree->console
                                                   : NULL;
    if (first && *first < 0)
        *first = index;
    else if (first)
        node->duplicate = 1;
    if (depth > 16)
        return;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling)
        claim(tree, child, depth + 1);
}

// A split's children share its extent along its axis. Fixed (px) children take theirs first;
// the shares divide what is left in proportion, scaled so they fill it (a hand edit whose shares
// do not sum to 1 still fills the area); a share below its floor gets the floor and the others
// divide the rest. The largest share takes whatever float rounding left over, so the children
// always meet the split's far edge exactly and the default layout's page ends where today's
// arithmetic ends it (window height minus the console).
static void place(PanelTree *tree, int32_t index, float x, float y, float width, float height, int console_open, uint32_t depth)
{
    PanelNode *node = &tree->nodes[index];
    node->placed = 1;
    node->x = x;
    node->y = y;
    node->width = width > 0 ? width : 0;
    node->height = height > 0 ? height : 0;
    if (node->kind != PANEL_SPLIT_X && node->kind != PANEL_SPLIT_Y)
        return;
    if (depth > 16)
        return;
    float extent = node->kind == PANEL_SPLIT_X ? node->width : node->height;
    // Pass 1: fixed children, in order, while there is room.
    float left = extent;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
        PanelNode *sibling = &tree->nodes[child];
        sibling->width = 0;  // the extent along the axis, until pass 3 places it
        if (is_hidden(sibling, console_open) || sibling->fraction > 0)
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
            if (is_hidden(sibling, console_open) || sibling->fraction <= 0)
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
            if (is_hidden(sibling, console_open) || sibling->fraction <= 0 || pinned[position])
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
                    if (child != largest && !is_hidden(sibling, console_open) && sibling->fraction > 0 && !pinned[position])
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
            place(tree, child, at, y, along, node->height, console_open, depth + 1);
        else
            place(tree, child, x, at, node->width, along, console_open, depth + 1);
        at += along;
    }
}

void panel_size_text(const PanelNode *node, char *text, size_t capacity)
{
    if (node->fraction <= 0)
        snprintf(text, capacity, "%gpx", (double)node->pixels);
    else if (node->pixels > 0)
        snprintf(text, capacity, "%g,%gpx", (double)node->fraction, (double)node->pixels);
    else
        snprintf(text, capacity, "%g", (double)node->fraction);
}

// The tree from the layout lines (shipped_only: the user's are skipped), placed. 0 when it has
// no root, no page or no toolbar.
static int build_tree(const ConfigTree *config, Arena *arena, float width, float height, int console_open, int shipped_only, PanelTree *tree)
{
    memset(tree, 0, sizeof *tree);
    tree->root = -1;
    tree->page = -1;
    tree->tabs = -1;
    tree->toolbar = -1;
    tree->console = -1;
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
        if (!is_layout(entry) || (shipped_only && !entry->shipped))
            continue;
        // A user line that replaces a shipped one (the same id) takes the shipped line's place among
        // its siblings, so resizing the tab strip does not move it under the page.
        const ConfigEntry *other = NULL;
        for (uint32_t at = 0; !shipped_only && at < config->count && !other; at++) {
            const ConfigEntry *candidate = &config->entries[at];
            if (candidate->shipped != entry->shipped && is_layout(candidate) && candidate->tab == entry->tab)
                other = candidate;
        }
        if (other && !entry->shipped)
            continue;  // placed where the shipped line it replaces was
        if (other)
            entry = other;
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
        }
        node->first_child = -1;
        node->next_sibling = -1;
    }
    if (tree->count == 0)
        return 0;
    // Children in file order: each node is appended to its parent's list. A node whose parent is
    // missing, or is not a split, is left out (nil): it never gets a rect.
    int32_t *last_child = arena_push(arena, tree->count * sizeof *last_child);
    if (!last_child)
        return 0;
    for (uint32_t index = 0; index < tree->count; index++)
        last_child[index] = -1;
    for (uint32_t index = 0; index < tree->count; index++) {
        PanelNode *node = &tree->nodes[index];
        if (node->parent == 0) {
            if (tree->root < 0)
                tree->root = (int32_t)index;
            continue;
        }
        int32_t parent = node_index(tree, node->parent);
        if (parent < 0 || parent == (int32_t)index)
            continue;
        uint8_t kind = tree->nodes[parent].kind;
        if (kind != PANEL_SPLIT_X && kind != PANEL_SPLIT_Y)
            continue;
        if (last_child[parent] < 0)
            tree->nodes[parent].first_child = (int32_t)index;
        else
            tree->nodes[last_child[parent]].next_sibling = (int32_t)index;
        last_child[parent] = (int32_t)index;
    }
    if (tree->root < 0)
        return 0;
    claim(tree, tree->root, 0);
    // The root takes the whole area whatever its size says: there is nothing beside it.
    place(tree, tree->root, 0, 0, width, height, console_open, 0);
    for (uint32_t index = 0; index < tree->count; index++) {
        const PanelNode *node = &tree->nodes[index];
        if (node->kind == PANEL_VIEW && node->placed && node->width >= 1 && node->height >= 1)
            tree->views++;
    }
    return tree->page >= 0 && tree->toolbar >= 0;
}

void panel_tree_from_config(const ConfigTree *config, Arena *arena, float width, float height, int console_open, PanelTree *tree)
{
    if (build_tree(config, arena, width, height, console_open, 0, tree))
        return;
    // Not usable as written: the shipped layout alone. The user's lines stay in the file (the
    // shown tree says it fell back) for whoever fixes them.
    if (build_tree(config, arena, width, height, console_open, 1, tree)) {
        tree->fallback = 1;
        return;
    }
    memset(tree, 0, sizeof *tree);
    tree->root = -1;
    tree->page = -1;
    tree->tabs = -1;
    tree->toolbar = -1;
    tree->console = -1;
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

// ---- the refresh -------------------------------------------------------------------------------------

static uint64_t hash_bytes(const char *bytes, size_t length)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t index = 0; index < length; index++) {
        hash ^= (unsigned char)bytes[index];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

static void refresh(Browser *browser)
{
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    browser->panel_refreshes++;
    float width = browser->panel_area_width;
    float height = browser->panel_area_height;
    PanelTree tree;
    panel_tree_from_config(browser->config, arena, width, height, browser->panel_console_shown, &tree);
    // page, tabs, toolbar, console: x, y, width, height each; all zero when there is no tree (no
    // config at all), which the skin reads as "use chrome_default_layout".
    float rects[16];
    memset(rects, 0, sizeof rects);
    int32_t pieces[4] = {tree.page, tree.tabs, tree.toolbar, tree.console};
    for (uint32_t piece = 0; tree.root >= 0 && piece < 4; piece++) {
        if (pieces[piece] < 0)
            continue;
        const PanelNode *node = &tree.nodes[pieces[piece]];
        rects[piece * 4 + 0] = node->x;
        rects[piece * 4 + 1] = node->y;
        rects[piece * 4 + 2] = node->width;
        rects[piece * 4 + 3] = node->height;
    }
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
        char title[160];
        uint32_t tab = node->tab ? node->tab : active ? active->id : 0;
        int tab_bound = node->source >= 0 && source_table[node->source].target != SOURCE_BROWSER;
        if (tab_bound)
            snprintf(title, sizeof title, "%u  %s \xC2\xB7 tab %u%s", node->id, node->source_name, tab, node->tab ? "" : " (active)");
        else
            snprintf(title, sizeof title, "%u  %s", node->id, node->source_name);
        size_t length = 0;
        const char *list = table_write_list(&sink, arena, node->width, node->height, title, &length);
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
        hashes[count] = hash_bytes(list, length) ^ ((uint64_t)node->id << 32) ^ (uint64_t)(node->x * 7 + node->y * 13);
        count++;
    }
    // Sent only when something differs from what the skin already has: a quiet panel costs a
    // rebuild and a compare, never a repaint.
    int changed = count != browser->panel_sent_count || memcmp(rects, browser->panel_sent_rects, sizeof rects) != 0;
    for (uint32_t index = 0; !changed && index < count; index++)
        changed = panels[index].id != browser->panel_sent_ids[index] || hashes[index] != browser->panel_sent_hashes[index];
    browser->panels_shown = count > 0;
    if (!changed)
        return;
    for (uint32_t index = 0; index < count; index++) {
        browser->panel_sent_ids[index] = panels[index].id;
        browser->panel_sent_hashes[index] = hashes[index];
    }
    browser->panel_sent_count = count;
    memcpy(browser->panel_sent_rects, rects, sizeof rects);
    PlatformPanels message;
    memset(&message, 0, sizeof message);
    message.laid_out = tree.root >= 0;
    message.page_x = rects[0];
    message.page_y = rects[1];
    message.page_width = rects[2];
    message.page_height = rects[3];
    PlatformRect *chrome[3] = {&message.tabs, &message.toolbar, &message.console};
    for (uint32_t piece = 0; piece < 3; piece++) {
        chrome[piece]->x = rects[(piece + 1) * 4 + 0];
        chrome[piece]->y = rects[(piece + 1) * 4 + 1];
        chrome[piece]->width = rects[(piece + 1) * 4 + 2];
        chrome[piece]->height = rects[(piece + 1) * 4 + 3];
    }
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

// ---- input -----------------------------------------------------------------------------------------

void panels_input(Browser *browser, const PanelInput *input)
{
    if (input->kind == PANEL_INPUT_CLOSE) {
        panels_close(browser, input->panel);
        return;
    }
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    PanelTree tree;
    panel_tree_from_config(browser->config, arena, browser->panel_area_width, browser->panel_area_height, browser->panel_console_shown, &tree);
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
    if (input->kind != PANEL_INPUT_CLICK || input->y < PANEL_HEADER_HEIGHT)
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

// ---- panel.add, panel.close --------------------------------------------------------------------------

static int layout_edit(Browser *browser, uint32_t id, const char *value, int remove)
{
    ConfigEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.key = CONFIG_LAYOUT;
    entry.scope = CONFIG_SCOPE_PANEL;
    entry.tab = id;
    entry.value = value ? value : "";
    return browser_config_edit(browser, &entry, remove);
}

// The newest view: the one with the largest id.
static int32_t newest_view(const PanelTree *tree)
{
    int32_t newest = -1;
    for (uint32_t index = 0; index < tree->count; index++) {
        if (tree->nodes[index].kind == PANEL_VIEW && (newest < 0 || tree->nodes[index].id > tree->nodes[newest].id))
            newest = (int32_t)index;
    }
    return newest;
}

uint32_t panels_add(Browser *browser, const char *source, uint32_t tab, char *error, size_t error_capacity)
{
    if (source_find(source, strlen(source)) < 0) {
        snprintf(error, error_capacity, "no source '%.60s' (about:about lists them)", source);
        return 0;
    }
    char tab_word[16];
    if (tab)
        snprintf(tab_word, sizeof tab_word, "%u", tab);
    else
        snprintf(tab_word, sizeof tab_word, "active");
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    PanelTree tree;
    panel_tree_from_config(browser->config, arena, 1000, 1000, 1, &tree);
    char value[200];
    char size[48];
    int failed = 0;
    if (tree.fallback) {
        // The user's lines made no usable tree (a hand edit with no page or no toolbar): they are
        // replaced, and the panel goes into the shipped layout.
        for (uint32_t index = 0; browser->config && index < browser->config->count; index++) {
            const ConfigEntry *entry = &browser->config->entries[index];
            if (is_layout(entry) && !entry->shipped) {
                if (layout_edit(browser, entry->tab, NULL, 1) != 0) {
                    snprintf(error, error_capacity, "the layout could not be written");
                    return 0;
                }
                index = (uint32_t)-1;  // the edit made a new tree: start over on it
            }
        }
        arena_reset(arena);
        panel_tree_from_config(browser->config, arena, 1000, 1000, 1, &tree);
    }
    if (tree.root < 0 || tree.page < 0) {
        snprintf(error, error_capacity, "there is no layout to add a panel to");
        return 0;
    }
    uint32_t next = panel_largest_id(browser->config) + 1;
    int32_t newest = newest_view(&tree);
    if (newest < 0) {
        // The first view: the page's place becomes a split, the page on the left and the panel
        // column on the right. The split keeps the page's id, parent and size, so closing the
        // last view can put the page line back as it was.
        const PanelNode *page = &tree.nodes[tree.page];
        uint32_t split = page->id;
        panel_size_text(page, size, sizeof size);
        snprintf(value, sizeof value, "%u split-x %s", page->parent, size);
        failed |= layout_edit(browser, split, value, 0) != 0;
        snprintf(value, sizeof value, "%u page 0.68", split);
        failed |= layout_edit(browser, next, value, 0) != 0;
        snprintf(value, sizeof value, "%u view 0.32 %s %s", split, source, tab_word);
        failed |= layout_edit(browser, next + 1, value, 0) != 0;
        if (failed) {
            snprintf(error, error_capacity, "the layout could not be written");
            return 0;
        }
        return next + 1;
    }
    int32_t parent = node_index(&tree, tree.nodes[newest].parent);
    if (parent < 0)
        parent = tree.root;
    const PanelNode *column = &tree.nodes[parent];
    uint32_t id = next;
    if (column->kind == PANEL_SPLIT_X) {
        // The view sits straight beside the page: put a column (split-y) in its place, holding
        // it and the new one.
        const PanelNode *old = &tree.nodes[newest];
        uint32_t split = next;
        panel_size_text(old, size, sizeof size);
        snprintf(value, sizeof value, "%u split-y %s", column->id, size);
        failed |= layout_edit(browser, split, value, 0) != 0;
        snprintf(value, sizeof value, "%u view 0.5 %s %s", split, old->source_name, old->tab ? "" : "active");
        if (old->tab)
            snprintf(value, sizeof value, "%u view 0.5 %s %u", split, old->source_name, old->tab);
        failed |= layout_edit(browser, old->id, value, 0) != 0;
        id = split + 1;
        snprintf(value, sizeof value, "%u view 0.5 %s %s", split, source, tab_word);
    } else {
        // Another row in the column (or a split someone wrote by hand): the same size as the
        // newest sibling, so the column divides evenly.
        panel_size_text(&tree.nodes[newest], size, sizeof size);
        snprintf(value, sizeof value, "%u view %s %s %s", column->id, size, source, tab_word);
    }
    failed |= layout_edit(browser, id, value, 0) != 0;
    if (failed) {
        snprintf(error, error_capacity, "the layout could not be written");
        return 0;
    }
    return id;
}

int panels_close(Browser *browser, uint32_t id)
{
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    PanelTree tree;
    panel_tree_from_config(browser->config, arena, 1000, 1000, 1, &tree);
    int32_t index = id ? node_index(&tree, id) : newest_view(&tree);
    if (index < 0 || tree.nodes[index].kind != PANEL_VIEW)
        return -1;
    layout_edit(browser, tree.nodes[index].id, NULL, 1);
    // A split left with one child gives its place to that child: a column left with one view
    // becomes that view (which keeps its id, so its scroll and expansion stay), and the split
    // panel.add made around the page becomes the page again under the split's id, which puts
    // the shipped page line back when it was that.
    int32_t parent = node_index(&tree, tree.nodes[index].parent);
    if (parent < 0 || parent == tree.root)
        return 0;
    int32_t only = -1;
    uint32_t left = 0;
    for (int32_t child = tree.nodes[parent].first_child; child >= 0; child = tree.nodes[child].next_sibling) {
        if (child == index)
            continue;
        left++;
        only = child;
    }
    if (left != 1)
        return 0;
    const PanelNode *split = &tree.nodes[parent];
    const PanelNode *child = &tree.nodes[only];
    char size[48];
    char value[200];
    panel_size_text(split, size, sizeof size);
    if (child->kind == PANEL_VIEW) {
        if (child->tab)
            snprintf(value, sizeof value, "%u view %s %s %u", split->parent, size, child->source_name, child->tab);
        else
            snprintf(value, sizeof value, "%u view %s %s active", split->parent, size, child->source_name);
        layout_edit(browser, child->id, value, 0);
        layout_edit(browser, split->id, NULL, 1);
    } else if (child->kind == PANEL_PAGE) {
        snprintf(value, sizeof value, "%u page %s", split->parent, size);
        layout_edit(browser, child->id, NULL, 1);
        // When that is exactly the shipped line for the split's id, the user's line goes instead:
        // add + close leaves config.txt as it was, not holding a copy of a default.
        int shipped_same = 0;
        for (uint32_t at = 0; browser->config && at < browser->config->count; at++) {
            const ConfigEntry *entry = &browser->config->entries[at];
            if (entry->shipped && is_layout(entry) && entry->tab == split->id && strcmp(entry->value, value) == 0)
                shipped_same = 1;
        }
        layout_edit(browser, split->id, shipped_same ? NULL : value, shipped_same);
    }
    return 0;
}
