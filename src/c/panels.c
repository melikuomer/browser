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

// A split's children share its extent along its axis by their fractions, scaled so they fill it
// (a hand edit whose fractions do not sum to 1 still fills the area).
static void place(PanelTree *tree, int32_t index, float x, float y, float width, float height, uint32_t depth)
{
    PanelNode *node = &tree->nodes[index];
    node->x = x;
    node->y = y;
    node->width = width;
    node->height = height;
    if (node->kind != PANEL_SPLIT_X && node->kind != PANEL_SPLIT_Y)
        return;
    if (depth > 16)
        return;
    float sum = 0;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling)
        sum += tree->nodes[child].fraction;
    if (sum <= 0)
        return;
    float at = node->kind == PANEL_SPLIT_X ? x : y;
    for (int32_t child = node->first_child; child >= 0; child = tree->nodes[child].next_sibling) {
        float share = tree->nodes[child].fraction / sum;
        if (node->kind == PANEL_SPLIT_X) {
            float extent = width * share;
            place(tree, child, at, y, extent, height, depth + 1);
            at += extent;
        } else {
            float extent = height * share;
            place(tree, child, x, at, width, extent, depth + 1);
            at += extent;
        }
    }
}

void panel_tree_from_config(const ConfigTree *config, Arena *arena, float width, float height, PanelTree *tree)
{
    memset(tree, 0, sizeof *tree);
    tree->root = -1;
    tree->page = -1;
    uint32_t count = 0;
    for (uint32_t index = 0; config && index < config->count; index++)
        count += is_layout(&config->entries[index]);
    if (count == 0)
        return;
    tree->nodes = arena_push(arena, count * sizeof *tree->nodes);
    if (!tree->nodes)
        return;
    for (uint32_t index = 0; index < config->count; index++) {
        const ConfigEntry *entry = &config->entries[index];
        if (!is_layout(entry))
            continue;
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
        node->fraction = line.fraction;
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
    // Children in file order: each node is appended to its parent's list. A node whose parent is
    // missing, or is not a split, is left out (nil): it never gets a rect.
    int32_t *last_child = arena_push(arena, tree->count * sizeof *last_child);
    if (!last_child)
        return;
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
        return;
    place(tree, tree->root, 0, 0, width, height, 0);
    for (uint32_t index = 0; index < tree->count; index++) {
        PanelNode *node = &tree->nodes[index];
        if (node->kind == PANEL_PAGE && node->width > 0 && node->height > 0) {
            tree->page = (int32_t)index;
            break;
        }
    }
    // No page placed: the default layout. A bad hand edit never hides the page.
    if (tree->page < 0)
        tree->root = -1;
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

static int has_layout(const ConfigTree *config)
{
    for (uint32_t index = 0; config && index < config->count; index++) {
        if (is_layout(&config->entries[index]))
            return 1;
    }
    return 0;
}

static void refresh(Browser *browser)
{
    Arena *arena = browser->panel_frame;
    arena_reset(arena);
    browser->panel_refreshes++;
    float width = browser->panel_area_width;
    float height = browser->panel_area_height;
    PanelTree tree;
    panel_tree_from_config(browser->config, arena, width, height, &tree);
    float page[4] = {0, 0, width, height};
    if (tree.root >= 0) {
        const PanelNode *node = &tree.nodes[tree.page];
        page[0] = node->x;
        page[1] = node->y;
        page[2] = node->width;
        page[3] = node->height;
    }
    PlatformPanel panels[PANEL_STATE_COUNT];
    uint64_t hashes[PANEL_STATE_COUNT];
    uint32_t count = 0;
    BrowserTab *active = browser_active(browser);
    for (uint32_t index = 0; tree.root >= 0 && index < tree.count && count < PANEL_STATE_COUNT; index++) {
        const PanelNode *node = &tree.nodes[index];
        if (node->kind != PANEL_VIEW || node->width < 1 || node->height < 1)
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
    int changed = count != browser->panel_sent_count || memcmp(page, browser->panel_sent_page, sizeof page) != 0;
    for (uint32_t index = 0; !changed && index < count; index++)
        changed = panels[index].id != browser->panel_sent_ids[index] || hashes[index] != browser->panel_sent_hashes[index];
    browser->panels_shown = count > 0 || tree.root >= 0;
    if (!changed)
        return;
    for (uint32_t index = 0; index < count; index++) {
        browser->panel_sent_ids[index] = panels[index].id;
        browser->panel_sent_hashes[index] = hashes[index];
    }
    browser->panel_sent_count = count;
    memcpy(browser->panel_sent_page, page, sizeof page);
    PlatformPanels message;
    message.page_x = page[0];
    message.page_y = page[1];
    message.page_width = page[2];
    message.page_height = page[3];
    message.count = count;
    message.panels = panels;
    browser->counters.platform_calls++;
    browser->platform.panels(browser->platform.context, &message);
}

int64_t panels_run(Browser *browser)
{
    if (browser->panel_area_width <= 0 || browser->panel_area_height <= 0 || !browser->platform.panels)
        return -1;
    int layout = has_layout(browser->config);
    // The default view: no layout lines and nothing on screen to take back. Nothing runs, and a
    // chrome change (which marks panels dirty) costs this compare.
    if (!layout && !browser->panels_shown) {
        browser->panels_dirty = 0;
        return -1;
    }
    int64_t now = browser_now(browser);
    if (!browser->panels_dirty && now < browser->panel_next_ms)
        return browser->panel_next_ms - now;
    browser->panels_dirty = 0;
    refresh(browser);
    browser->panel_next_ms = now + PANEL_REFRESH_MS;
    return layout ? PANEL_REFRESH_MS : -1;
}

void panels_area(Browser *browser, float width, float height)
{
    if (width == browser->panel_area_width && height == browser->panel_area_height)
        return;
    browser->panel_area_width = width;
    browser->panel_area_height = height;
    browser->panels_dirty = 1;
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
    panel_tree_from_config(browser->config, arena, browser->panel_area_width, browser->panel_area_height, &tree);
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
    panel_tree_from_config(browser->config, arena, 1000, 1000, &tree);
    uint32_t next = panel_largest_id(browser->config) + 1;
    char value[200];
    int failed = 0;
    if (tree.root < 0) {
        // The first panel: the page on the left, the panel column on the right. Layout lines that
        // made no tree (a hand edit with no page) are replaced.
        for (uint32_t index = 0; index < tree.count; index++)
            failed |= layout_edit(browser, tree.nodes[index].id, NULL, 1) != 0;
        uint32_t root = next;
        failed |= layout_edit(browser, root, "0 split-x 1", 0) != 0;
        snprintf(value, sizeof value, "%u page 0.68", root);
        failed |= layout_edit(browser, root + 1, value, 0) != 0;
        snprintf(value, sizeof value, "%u view 0.32 %s %s", root, source, tab_word);
        failed |= layout_edit(browser, root + 2, value, 0) != 0;
        if (failed) {
            snprintf(error, error_capacity, "the layout could not be written");
            return 0;
        }
        return root + 2;
    }
    int32_t newest = newest_view(&tree);
    int32_t parent = newest >= 0 ? node_index(&tree, tree.nodes[newest].parent) : tree.root;
    if (parent < 0)
        parent = tree.root;
    const PanelNode *column = &tree.nodes[parent];
    uint32_t id = next;
    if (newest >= 0 && column->kind == PANEL_SPLIT_X) {
        // The view sits straight beside the page: put a column (split-y) in its place, holding
        // it and the new one.
        const PanelNode *old = &tree.nodes[newest];
        uint32_t split = next;
        snprintf(value, sizeof value, "%u split-y %g", column->id, old->fraction);
        failed |= layout_edit(browser, split, value, 0) != 0;
        snprintf(value, sizeof value, "%u view 0.5 %s %s", split, old->source_name, old->tab ? "" : "active");
        if (old->tab)
            snprintf(value, sizeof value, "%u view 0.5 %s %u", split, old->source_name, old->tab);
        failed |= layout_edit(browser, old->id, value, 0) != 0;
        id = split + 1;
        snprintf(value, sizeof value, "%u view 0.5 %s %s", split, source, tab_word);
    } else {
        // Another row in the column (or a split someone wrote by hand): the same share as the
        // newest sibling, so the column divides evenly.
        float fraction = newest >= 0 ? tree.nodes[newest].fraction : 0.3f;
        snprintf(value, sizeof value, "%u view %g %s %s", column->id, fraction, source, tab_word);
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
    panel_tree_from_config(browser->config, arena, 1000, 1000, &tree);
    int32_t index = id ? node_index(&tree, id) : newest_view(&tree);
    if (index < 0 || tree.nodes[index].kind != PANEL_VIEW)
        return -1;
    uint32_t closing = tree.nodes[index].id;
    uint32_t views = 0;
    for (uint32_t at = 0; at < tree.count; at++)
        views += tree.nodes[at].kind == PANEL_VIEW;
    if (views <= 1) {
        // The last view: every layout line goes, and the page fills the area again (the default).
        for (uint32_t at = 0; at < tree.count; at++)
            layout_edit(browser, tree.nodes[at].id, NULL, 1);
        return 0;
    }
    layout_edit(browser, closing, NULL, 1);
    // A column left with one view gives its place to that view.
    int32_t parent = node_index(&tree, tree.nodes[index].parent);
    if (parent >= 0 && parent != tree.root) {
        int32_t only = -1;
        uint32_t left = 0;
        for (int32_t child = tree.nodes[parent].first_child; child >= 0; child = tree.nodes[child].next_sibling) {
            if (child == index)
                continue;
            left++;
            only = child;
        }
        if (left == 1 && tree.nodes[only].kind == PANEL_VIEW) {
            const PanelNode *view = &tree.nodes[only];
            char value[200];
            if (view->tab)
                snprintf(value, sizeof value, "%u view %g %s %u", tree.nodes[parent].parent, tree.nodes[parent].fraction, view->source_name, view->tab);
            else
                snprintf(value, sizeof value, "%u view %g %s active", tree.nodes[parent].parent, tree.nodes[parent].fraction, view->source_name);
            layout_edit(browser, view->id, value, 0);
            layout_edit(browser, tree.nodes[parent].id, NULL, 1);
        }
    }
    return 0;
}
