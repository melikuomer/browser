# RAD Debugger UI: what the code does (read 2026-10-24, for the browser's panels work)

Source: ~/scratch/raddbg-ref/raddebugger (shallow clone of github.com/EpicGames/raddebugger, master 771f63d,
MIT). Read-only reference: never build or run anything from it. Paths below are relative to that clone.

## Facts (each read in the code)

- A view is an expression plus a rect: `void name(E_Eval eval, Rng2F32 rect)` (src/raddbg/raddbg_core.h:27,
  RD_VIEW_UI_FUNCTION_SIG). Views are looked up by name in a hash map (rd_view_ui_rule_from_string,
  raddbg_core.c:76; called at :5152 for the tab being drawn).
- Seven hand-written visualizers only (src/raddbg/raddbg_views.c): null 2317, text 2330, disasm 2685, memory 2955,
  bitmap 4885, color 5270, geo3d 5495. Everything else is the generic `watch` table.
- 18 of the 26 fixed tabs are the watch table over a `query:` expression over the debugger's own state
  (locals, registers, globals, call_stack, targets, breakpoints, threads, processes, modules, ...):
  src/raddbg/raddbg.mdesk:23-45 (RD_WatchTabFastPathTable, is_query column), expanded in
  src/raddbg/generated/raddbg.meta.h:553 (RD_FixedTabXList). Output is the `text` view over `query:output`.
  Settings and the command palette are the same table: `query:user_settings`, `query:project_settings`,
  `query:commands` (grep "query:" in src/raddbg).
- The table is windowed: only visible rows are built (EV_WindowedRowList,
  src/eval_visualization/eval_visualization_core.h:182). Expansion state is per view, keyed by EV_Key
  (parent hash + child id, :10), not by pointer (EV_View, :45).
- The generic table rests on a typed expression evaluator: src/eval + src/eval_visualization are 12 743 lines
  (wc -l of their .c files). That is what makes one table able to show anything.
- Panels have no state of their own: the panel tree is rebuilt from the config tree into an arena each frame
  (cfg_panel_tree_from_cfg, src/config/config_panels.c:20). A config node is a string with tree links and an id
  (CFG_Node, src/config/config_core.h:31). Under window -> `panels`: a numeric child ("0.70") is a split child
  holding its fraction of the parent; an identifier child is a tab (a view); a `selected` child marks the focused
  panel / selected tab; `split_x` on the window picks the root axis; `tabs_on_bottom`, `zoom_root` are options.
- Lookups that find nothing return read-only nil sentinels (cfg_nil_panel_node, config_panels.h:46;
  &cfg_nil_node), never NULL.
- The default layout is a command that writes config nodes (RD_CmdKind_ResetToDefaultPanels,
  raddbg_core.c:15636): root split 0.70 / 0.30, the right side 0.25 / 0.50 / 0.25 with targets; watches, output,
  breakpoints; call_stack, threads.
- Per-view persistent state (scroll, expansion, a view-lifetime arena, the filter/query buffer) lives in a hash
  keyed by the config node's id with last_frame_index_touched (RD_ViewState, raddbg_core.h:123).
  Not read: the eviction code for untouched view states (assumed, not verified).
- UI core is immediate mode with keyed boxes cached across builds (UI_Box hash links,
  first/last_touched_build_index, src/ui/ui_core.h:366-421); input is an event list that boxes consume
  (ui_next_event / ui_eat_event, ui_core.h:836-837).
- Sizes: raddbg_core.c 19 003 lines, raddbg_views.c 5 617, raddbg_widgets.c 4 334, ui_core.c 3 535.

## What the browser takes from it (coordinator's inference, not facts)

- Sources are named C functions returning typed rows (name, value, kind, children, editable), not an expression
  language. One table visualizer draws any source (windowed). A few special visualizers: page, text field
  (URL bar), console, media frame.
- The panel tree is derived from config each frame into the frame arena; panels hold source *names* (tab ids,
  not pointers); a source whose target is gone evaluates to a visible "gone" row, never a dangling read.
- Persistent per-panel state keyed by panel id with a last-touched frame.
- The default layout is shipped config that reproduces today's chrome exactly.
- The layout needs nesting; the browser's config (#86) is line-based with scopes. Decide the format in the design
  (a nested section in config.txt preferred over flat path lines).
