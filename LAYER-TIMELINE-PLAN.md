# Layer Timeline — an After Effects–style layer/property timeline for Natron

**Status:** local research + implementation plan only. No Natron code changed, nothing committed or pushed.
**Revised:** 2026-12-21, after the second scope clarifications (Solo = viewer pin, markers deferred, no graph-editor overlay).
**Natron baseline:** workspace `Natron/` fork at `bed094b8c` (2026-10-13, “livelink: self-reporting panel errors + iconless new rows”).
**EffectCraft baseline studied:** `storytold/effectcraft` at `fac86c5` (v0.27.1, 2026-12-20), shallow research clone, read-only.
**Target artefact:** a new dockable pane, working name **Layer Timeline** (tab label `Layer Timeline`, script name `layerTimeline`), beside the existing Dope Sheet, Curve Editor and Viewer scrub bar.

---

## 0. Executive summary

1. **Build a new pane, not a patched old Dope Sheet.** The existing `DopeSheetEditor` only knows nodes whose settings panels have been opened, drops non-animatable nodes, and hides non-animated dimensions. The new pane has the opposite contract: **every layer-worthy node in the active timeline scope is always listed**, independent of selection, animation, viewer connection or settings panel, and every visible parameter is listed under it.
2. **Copy EffectCraft's interaction shell, not an After Effects layer-stack engine.** Layer rows, columns, twirl-down parameter tree, stopwatches, key diamonds, coloured bars, ruler/CTI, search, undo and selection feel follow EffectCraft. Natron's node graph remains the compositor.
3. **Active range = Natron's existing per-node Lifetime** (accepted). Trimming the bar adjusts Lifetime. Out-of-range follows Natron bypass/pass-through semantics.
4. **Body drag moves the layer's keys with it** (accepted and required). Because Natron's curves live in project time, body drag shifts the active range **and every keyframe of the node** by the same whole-frame delta; for a Group layer it recurses through all keys inside the Group's sub-timeline. Trim edges never move keys. This reproduces AE's “animation travels with the layer” without inventing a render-time layer-time transform. Expressions and non-keyed time behaviour (simulations, Read source frames, Retime nodes, etc.) stay at project time and are documented as such.
5. **Group nodes open as sub-timelines** (accepted). One pane navigates a scope stack: `Project › Group A › Group B` via a clickable breadcrumb. A Group is one layer in its parent timeline; opening it shows its internal nodes as layers with their own outline order, selection sync and per-scope view state. This mirrors an AE precomp timeline opened for editing / a Resolve Composite Shot sub-timeline.
6. **Layer order is presentation-only** (accepted): node-graph wiring decides compositing. Default order is computed downstream-first topological order; dragging rows reorders the outline visually and persists per scope; it never changes rendering. The UI states this.
7. **First round includes Solo, Cache and Expressions; Markers are deferred.**
   - **Solo is a viewer pin, not a render/Solo engine feature.** Clicking Solo on a layer connects that node's output to the **active viewer**; untoggling reconnects the viewer to the previously connected node/input. It never touches Writers or Renderer outputs. No project persistence, no render-graph exclusion, no NodeSerialization changes. Implementation can use Natron's Viewer `InspectorNode` input switching, preferably via a transient viewer override that does not pollute project graph edges/save files (M0 spike).
   - **Cache** reuses Natron's global ViewerCache and `CacheSignalEmitter`; the existing Viewer mini-timeline already draws it.
   - **Expressions** reuse Natron's per-dimension knob expression engine, validation, evaluation and undo support; the pane gets expression indicators, rows and an inline editor.
   - **Markers** (composition/layer markers) are deferred; no marker engine data, serialization or UI is in round one.
8. **Graph editor overlay is excluded.** The existing **Curve Editor** is Natron's graph editor and stays the place for value graphs/handles. This pane does not embed a value-graph mode and has no deferred “overlay” item.
9. **No fake AE controls.** Beyond Eye, Solo (viewer pin) and pane-local Lock/Shy, the other AE layer switches/modes/columns (Audio, blend modes, Preserve Transparency, parent, track matte, collapse/quality/fx/frame blending/motion blur/adjustment/3D, stretch/slip, work-area) remain absent/deferred until they have true Natron meaning. §3.10 gives the direct-equivalent answer table.
10. **Performance is a design constraint.** Custom-painted, virtualised outline and graph views; shared row model; cached font/glyph assets; keys culled by time range; no `QTreeWidget`, no widget per row/key; cache/CTI repaints separated from structural rebuilds.

### 0.1 Locked decisions from the user

| # | Decision |
|---|---|
| D1 | Out-of-range uses Natron's Lifetime/bypass semantics. |
| D2 | Outline order never influences compositing; node graph decides rendering. Visual reorder is allowed. |
| D3 | A Natron Group opens as a sub-timeline inside the pane (Parent timeline › sub-timeline), like a precomp/Composite Shot. |
| D4 | Moving a layer bar body moves **all of that layer's keys** with it; recursive for Group layers (confirmed). |
| D5 | Solo, Cache and Expressions are first-round features. **Markers are deferred.** |
| D6 | **Solo = connect this node's output to the active viewer; untoggle reverts the viewer to its previously connected node; Writers are never affected.** |
| D7 | Range may move beyond project bounds with overscroll (confirmed). |
| D8 | Expressions inline multiline/validation/per-dimension add/remove in round one; property pick-whip drag deferred. |
| D9 | Precomp nodes stay opaque; their internal AppInstance is not a timeline scope (not needed in round one). |
| D10 | No graph editor in this pane — use the existing Curve Editor. |

**“First round” = milestones M0–M4 (§6).** M5 is optional follow-up only (deferred markers, Read source extent/slip, work area, etc.).

### 0.2 One Solo detail to confirm (not a blocker for M0)

- **S1 — Solo pin lifetime/scope:** recommended: **one active solo pin per ViewerTab**, transient (not saved, not undoable); toggling Solo on node B while A is pinned in the same viewer moves the pin to B while remembering the original pre-solo viewer input, so untoggling B restores that original input; other ViewerTabs have independent pins; the pane's Solo column reflects the active viewer. Solo is enabled only when the node belongs to the same NodeCollection/scope as the active viewer (in practice the root/or same-scope viewer); inside a Group sub-timeline, Solo is disabled with a tooltip unless a viewer belonging to that Group is active. See §3.8 and §9.

---

## 1. Research: how EffectCraft's Timeline works

### 1.1 Data model behind the timeline

| Concept | EffectCraft representation | Relevance to Natron |
|---|---|---|
| Composition | `Comp { duration, frame_rate, layers, work_area, markers, … }` (`crates/project/src/comp.rs`) | One timeline per comp; layer `#1` is top row. Natron: one project root or Group scope. |
| Layer | `Layer { id, name, source, label, comment, start_time, in_point, out_point, stretch, switches, blend_mode, preserve_transparency, track_matte, parent, markers, props }` (`crates/project/src/layer.rs`) | Single object with timing, flags and property tree. Natron analogue: node + knobs (no native layer timing beyond Lifetime). |
| Source | Solid / Text / Shape / Footage / Comp / Null / Camera / Light / Model / Primitive | Type icon and source-dependent switches. |
| Timing | `start_time`, `in_point`, `out_point`, `stretch`; `is_active_at(t)=in ≤ t < out`; `layer_time(t)=(t−start_time)/stretch`; `comp_time(lt)=start_time+lt×stretch` | Keys/markers stored in **layer time**. Natron has no generic layer time; §3.5 gives the first-round equivalence. |
| Property tree | `PropGroup` with child `Property` or nested groups (`crates/project/src/props.rs`) | Transform/Masks/Effects/Text/Contents/styles. Natron: knob pages/groups tree. |
| Property | `{ uid, match_id, name, value, keys, expr, ui, spatial, hold_only, shown_dims, static_only, … }` | `ui=Hidden` skips; `static_only` shows without stopwatch. Expressions appear as inline rows. |
| Keyframe | layer time + vector value + interpolation | One diamond per property per key time. Natron: curves per dimension. |
| Label | palette colour id | Drives bar colour/swatch. Natron: node colour. |
| Switches | `video, audio, solo, locked, shy, collapse, quality, sampling, effects, frame_blend, motion_blur, adjustment, three_d, guide` | Most have no Natron layer equivalent (§3.10). |
| Marker (deferred) | `Marker { time, duration, comment, label, … }` on Comp/Layer | Exists in EffectCraft; explicitly deferred for this project. |

**Timing operations** (`crates/engine/src/cmd/layer/timing.rs`):
- **Move body** shifts `start_time`, `in_point`, `out_point` together; layer-time keys travel with the layer.
- **Trim In/Out** moves only `in_point`/`out_point`; keys stay where they are relative to the layer.
- **Slip** changes `start_time` under fixed in/out; keys/markers follow the source as implemented.
- Whole comp-frame snapping, comp-range clamping, min one frame between In/Out; relative trims move each selected layer by the same delta; `stretch` scales/reverses layer time, with Time Remap as property override.

### 1.2 Timeline panel anatomy and behaviour

Primary source: `crates/ui-egui/src/panels/timeline.rs` (~350 KB), tests `crates/ui-egui/src/panels/timeline/tests.rs`, `crates/ui-egui/tests/it/ui_timeline_*.rs`, `ui_keyframes.rs`, `ui_workspace_focus.rs`; docs `docs/ui-parity.md`, `docs/agents.md` (“Timeline: layer order, properties and shortcuts”).

**Layout**
- Draggable **outline splitter**: left outline/columns, right time area. Header above: current-time display, search, composition switches. Under header: column-header row left, 34 px ruler right. Shared vertical scroll for rows; horizontal scroll/zoom for right side; footer zoom/key navigation and horizontal scrollbar.
- Dark compact theme, ~19–23 pt rows, alternating stripes aligned outline↔graph, selected layer name in a light cell with dark text; selected layer bar slightly brighter with thin inner outline.
- Expression rows grow with text; waveform rows (EffectCraft) are triple height.

**Columns (AE order, 13 in EffectCraft)**
`A/V Features, Keys, Label, #, Layer Name, Comment, Switches, Modes, Parent & Link, In, Out, Duration, Stretch`.
- Name always shown; others toggle/resize/reorder from header (user state).
- Property values align to the `Switches` column x-position when it sits right of Name, else past Name (and Comment/Parent cells); outline grows horizontally when deep indentation needs room.

**Always-present layer rows**
- Every layer exists as a row; omitted only by Hide Shy or search exclusion. Animation never filters.
- A/V: Video/eye, Audio/speaker, Solo, Lock. Label swatch, `#`, twirl, source icon, name (guide mark). Switches: Shy, Collapse, Quality, Fx, Frame Blend, Motion Blur, Adjustment, 3D. Modes: blend dropdown + Preserve Transparency. Parent pick whip/dropdown; Track Matte pick whip/dropdown; optional In/Out/Duration/Stretch.
- Click row selects (Shift range, Cmd/Ctrl toggle); locked rows can't be selected. Controls clicked on a selected row apply to the whole selection where applicable; unselected row affects that layer alone; Alt-click A/V features sets selected layers separately.
- Row drag reorders stack (semantic in EffectCraft). Enter/double-click name inline renames (Enter/click-away commits, Esc cancels). Double-click a precomp layer row/bar opens its comp timeline (EffectCraft supports tabs per open comp).

**Property tree**
- Twirling layer shows its `PropGroup` children; empty Masks/Effects groups hidden; 3D-only groups limited to 3D layers; `ui=Hidden` omitted.
- Group rows: effect `fx` switch, layer-style/shape-item eye, Reset button, effect colour label bar, mask-mode popup, nested twirl. Shape Contents and text animator containers are flattened.
- Property rows: previous/add-remove/next key navigator (Keys column, or A/V when Keys hidden), stopwatch, name, value cells, optional property pick whip, key diamonds.
- Stopwatch on adds a key at current time with current value; off keeps current-time value and clears keys. Alt-click or menu adds an expression; an inline expression row (grows with lines, resizable) appears below the property.
- Search matches layer/property names and reveals matching items plus enclosing groups, overriding collapse; clearing restores previous open state. Reveal shortcuts: A/P/S/R/T/M/F/E/L, doubles AA/PP/SS/RR/TT/MM/FF/EE/LL/UU, Shift toggles, Ctrl/Cmd+` twirls selected; with no layer selected apply to all.
- Property menu: Reset, Edit Value…, Separate Dimensions, Add/Remove Expression, Add Property to Essential Graphics.

**Bars and keys**
- Bar spans `[in_point, out_point)` at row y; label colour muted toward grey, selected brighter/outlined. Trim zones at ends (cursor resize). Drag edges trims selected layers from own edges; body moves them (keys travel via layer-time). Short bars keep trim zones, Out on top when tiny.
- Shift-drag snaps moving bar ends/keys within 8 px to CTI, comp markers, layer markers, keys, work-area edges, other bars; whole frames, measured from pointer so no stickiness.
- Source extent ghost behind footage/precomp bar; bar portions beyond source start/end striped; dragging ghost slips source. Time-remapped layers skip striping.
- Keys only on property rows (not aggregated on collapsed bar), at `comp_time(key.time)`; projection search handles reversed/subframes; glyph style reflects interpolation/selection. Click/Shift/Cmd select, drag/marquee, Delete, copy/paste, interpolation options; graph editor overlay replaces time graph with value graphs.
- Ruler scrubbing, snapping; wheel zoom at pointer; playback viewport paging to keep CTI; Fit/Frame zoom; typed numeric fields with Tab/Shift+Tab navigation between values; frames/timecode formats.

**Performance techniques worth copying**
- Cached row projection by structural signature; draw only visible rows.
- Batched key drawing, projected-range culling, fixed-size hit tests via binary search.
- On-demand menus; no O(layers²) per paint; pointer-drag state kept local.

### 1.3 Essential vs EffectCraft-specific

**Copied:** always-listed layers; expandable parameter tree; stopwatches/key diamonds; bars with range editing and body move; key navigation/editing; selection/hover/context menus; splitter; ruler/CTI zoom/paging; search/collapse/reveal; undo; cache/expressions presentation.

**Not copied:** layer-time render foundation (`start_time/stretch/remap`); full layer switches for audio/blend/parent/matte; semantic stack order; source-extent ghosts/slip; work area; **graph editor overlay (use Natron's Curve Editor)**; Essential Graphics/expression pick whip; waveform rows; markers (EffectCraft feature, deferred here).

---

## 2. Natron as it exists today

### 2.1 Model mismatches to respect

| Area | Natron today | Consequence |
|---|---|---|
| Composition | One project = one timeline + node DAG. Groups are nested `NodeGroup` collections with their own `NodeGraph`; all scopes share project time/range. | Pane navigates scopes (root project or Group). No per-group duration/time origin. |
| Nodes | Root/group nodes, hidden/helper nodes, multi-instance containers, Roto/GroupIO internals, Viewer/Write, Backdrop/Dot. | Define layer-worthy nodes per scope; Group layer in parent, scope when opened. |
| Parameters | Flat knob list with `KnobPage`/`KnobGroup` parent tree via `getParentKnob()`; many multi-dimensional. | Layer → groups → property rows; one property row per knob, dimension subrows when needed. |
| Animation | Per-knob, per-dimension `Curve`; curve times `double`, project frame `SequenceTime` int. Expressions Python per dimension with validation/listeners. | Keys are project-time and whole-frame in v1. Expressions per knob/dim. |
| Timing | Project range; Lifetime is only generic per-node active window. Reader frame knobs/Retime/TimeOffset/FrameRange affect specific branches. | Active range = Lifetime. Keys stay project-time unless explicitly shifted with bar. No generic stretch/slip. |
| Selection | Each `NodeGraph` holds `_selection`; only main graph exposed via `Gui::getSelectedNodes()`. Group graphs are separate NodeGraph tabs created by `Gui::createGroupGui`. | Selection sync follows active scope's NodeGraph; needs selection signal per graph. |
| Viewer / Solo | No graph Solo. Viewer tabs wrap an `InspectorNode` with dynamic inputs and active A/B inputs (`getActiveInputs`, `setActiveInputAndRefresh`, `ViewerTab::connectToInput`, `Gui::getActiveViewer`). | Solo can be a **viewer input pin**, not an engine render flag. M0 spike picks transient override vs InspectorNode connection. |
| Undo | Per-pane `QUndoStack` registered with `Gui`; old Dope Sheet has key/trim/slip commands; expression command exists. | New pane registers own stack; Solo/viewer pins are not undoable project edits. |
| Markers | No composition/layer timeline markers (`TrackMarker` is tracking only). | Deferred. |
| Cache | Global application ViewerCache (`Cache.h`, `AppManager::getOrActivateViewerCacheSignalEmitter`) emits added/removed/storage-changed/cleared signals; RAM/disk storage. Viewer mini-timeline draws it. | Reuse for timeline cache strip; no engine changes. |
| UI | Qt 6 Widgets + Natron theme; old Dope Sheet/Curve Editor GL; NodeGraph QGraphicsScene. | New custom QPainter widgets with shared scrollbars. |
| Build | CMake GLOBs `Gui/*.cpp/*.h`, AUTOMOC; `Gui/Gui.pro` also lists files; Shiboken GUI bindings generated. | Add files, rerun CMake; no Python/Shiboken changes in v1. |

### 2.2 Existing pieces to reuse

| Asset | Where | Use |
|---|---|---|
| Node Lifetime | `Engine/Node.{h,cpp}`: `kLifeTimeNodeKnobName`, `kEnableLifeTimeNodeKnobName`, `isLifetimeActivated`, `setNodeDisabled`, `isNodeDisabled` (~1858–1878 creation) | Active range storage and bypass semantics; fix grouped bug. |
| Disable knob / Eye | `Node::setNodeDisabled`, `getDisabledKnob` | A/V Video/Eye switch. |
| Knob/Curve API + signals | `Knob.h`: `getCurve`, `setKeyFrame`, `deleteValueAtTime`, `moveValueAtTime`, `setInterpolationAtTime`, `cloneCurve`, keyframe signals, `Curve::getKeyFrames_mt_safe` | Read curves, edit keys, react to external edits. |
| Expression API | `Knob.h`: `getExpression(dim)`, `setExpression(dim,text,hasRet,failIfInvalid)`, `validateExpression`, `isExpressionValid`, `clearExpression`, `isExpressionUsingRetVariable`, dependencies | Expression rows/editor/validation/remove per dimension. |
| Expression undo/reference | `Gui/KnobUndoCommand.cpp` `SetExpressionCommand`; `KnobGui10.cpp`/`EditScriptDialog.*` | Adapt undo, multi-line editing affordances. |
| Knob tree | `getParentKnob`, `KnobPage/KnobGroup::getChildren` | Property grouping. |
| Group/scope machinery | `NodeGroup` (`getNodes`, `getNodeGraph`, `getOutputNodeInput`), `Gui::createGroupGui`, `Node::isEffectGroup`, `Engine/GroupInput.h/GroupOutput.h` | Sub-timeline scopes and scope NodeGraph selection. |
| Node metadata | `getLabel/labelChanged`, `getScriptName`, `getFullyQualifiedName`, `disabledKnobToggled`, color via NodeGui, extra label | Names/colours/switches. |
| Viewer APIs | `Gui::getActiveViewer()`, `Gui::getViewersList()`, `ViewerTab::connectToInput`, `InspectorNode::getActiveInputs/setActiveInputAndRefresh`, `Gui/NodeGraph30.cpp connectCurrentViewerToSelection` | Solo viewer pin; inspect/restore viewer inputs, not Writers. |
| Viewer cache | `Cache.h` `CacheSignalEmitter`; `AppManager::getOrActivateViewerCacheSignalEmitter`; `TimeLineGui.cpp` cached-frame handling; Settings cached/disk colors | Cache strip. |
| Undo patterns | `DopeSheetEditorUndoRedo.*` (key move/transform/remove/interpolation/paste, cloneCurve snapshots, holder begin/endChanges, merge IDs) | Command implementations decoupled from old Dope model. |
| Timeline seek | `TimeLine::seekFrame(frame,false,0,reason)`, `TimelineChangeReasonEnum`, `frameChanged` | CTI/scrub/playback sync. |
| Settings | Dope Sheet/timeline/cache colours, UI scale | Theme tokens. |
| Licensing | Natron GPL-2.0-or-later; EffectCraft MIT/Apache-2.0 | Reimplement; do not copy Rust source, SVGs/icons, fonts or assets. |

### 2.3 Gaps and engine/GUI work required

1. **Lifetime ignored in groups.** `Node::isNodeDisabled()` returns for `NodeGroup` parent before checking node lifetime; IO-container branch similarly. Fix so effective disable = manual disable OR lifetime-out-of-range OR parent/group disabled/IO disabled at every depth. Test root, grouped, nested-group, disabled parent, IO container, time boundaries.
2. **Disabled means pass-through, not gone** (accepted for Lifetime). No change beyond fixing coverage; out-of-range continues to pass the preferred input/fail RoD if none.
3. **Lifetime affects OFX effect duration.** `OfxImageEffectInstance::getEffectDuration()` returns `last−first+1` while lifetime active. Spike with real OFX generators/transitions; if unintended, gate bypass on a dedicated range knob pair that doesn't change `getEffectDuration`.
4. **Cache invalidation on range changes.** `setNodeDisabled` clears action cache; confirm setting `nodeLifeTime`/`enableNodeLifeTime` invalidates cached RoD/render, refreshes viewers and Writer output at bounds; add explicit invalidation if missing.
5. **No project-scope node added/removed signal.** `NodeCollection` is non-QObject; root mutations go through `addNode/removeNode/clearNodesInternal`. Add observer/virtual hook so `Project` and `NodeGroup` emit structure-changed; cover undo/redo, paste, group creation and loading.
6. **No NodeGraph selection signal.** All `_selection` mutation paths are silent. Add coalesced `selectionChanged()` on all graphs; sync active scope graph.
7. **Group NodeGraph availability.** Group graphs created by `Gui::createGroupGui` when groups are created/loaded. Opening an existing Group scope must find/create/use that graph (same path, no duplicate tabs) or start pane-local selection until available.
8. **Dynamic knob lists.** User params can add/remove/reorder (`ManageUserParamsDialog`, `recreateUserKnobs`). While pane visible reconcile with low-frequency structure fingerprint (names/parents/dims); rebuild immediately on node structure signals.
9. **New timeline seek reason** `eTimelineChangeReasonLayerTimelineSeek` in `Global/Enums.h`.
10. **Solo viewer pin mechanism (new GUI/viewer work, not engine render Solo).** Need active-viewer selection, remembering exact previous viewer input (input slot + connected node, including empty), connecting node N to active viewer and making it active, untoggling restore, cleanup when viewer closes/node deleted/project changes, never affecting Writers, never serializing transient pin into `.ntp`, and restricting to same-scope nodes. Prefer a transient `InspectorNode`/`ViewerInstance` display override; fallback uses dynamic inspector inputs with save suppression. Spike in M0 (§3.8, §4.6). If active viewer is in a different collection from an internal Group node, Solo must be disabled/shown unavailable for that scope rather than cross-connecting illegally.
11. **Sub-timeline scope state** path/breadcrumb, per-scope state, recursive body move through Groups. No new engine “composition” object; a scope is Project root or a Group's NodeGroup.

---

## 3. Product definition

### 3.1 Name, placement, scope

- **Label:** `Layer Timeline`; **class:** `LayerTimeline`; **script name:** `layerTimeline`.
- Registered like `DopeSheetEditor`/`CurveEditor`: new top-level pane tab, hidden initially, available in pane chooser, movable/splittable; existing panes untouched.
- **One pane navigates nested scopes.** Root = project. Opening a Group layer pushes its internal NodeGroup as sub-timeline; nested Groups recurse. Header breadcrumb `Project name › Group A › Group B`, clickable crumbs + Back/Up. No multi-tab strip in round one; multiple panes work independently. Precomp nodes stay opaque one-layer nodes (not needed as scopes).
- Per-scope state kept in memory while navigating and across pane hide/show; persistence across sessions in M4.

### 3.2 Nodes that become layers (per scope)

For active scope (root Project or Group NodeCollection), list **every layer-worthy node** in that collection regardless of animation, selection, viewer connection or panel state. Exclude:

- outputs/utilities: `Viewer`, `Write`, `Backdrop`, `Dot`;
- boundary/internal: `GroupInput`, `GroupOutput`, Roto/internal helpers, hidden multi-instance helpers, nodes without NodeGui/not part of project (`!isPartOfProject()`), file-dialog viewers;
- children of nested Groups (nested Group is one layer row in this scope; open it for its own sub-timeline).

Include all others: Read, generators, effects/filters, Merge, Transform, Roto, Tracker, Deep, particle/3D nodes, Groups, Precomp (opaque), transitions, user-group nodes, unreachable nodes. For Group scope, internal nodes are layers; its GroupInput/Output excluded. Nodes disarmed by Eye/Lifetime still listed (dimmed).

Identity/key: node script name within scope/hierarchy + scope key; pointers weak. Row `#` = displayed outline index. Scope node-list and knob-tree changes rebuild scope snapshot.

### 3.3 Outline order and visual reorder

- **Computed default per scope:** downstream-first topological order from scope outputs (viewer/writer at root, Group output at Group scope), following effective inputs (ignore Dot); unreachable layer nodes appended in collection order; ties by creation order. Recompute on structural change only.
- **Manual visual order per scope:** dragging a row (or selected rows) reorders the outline visually. **Never affects compositing**; node graph remains source of truth. Persist per-scope in pane state (M4); drop entries for missing nodes; new nodes append. Row context menu “Reset Layer Order” clears manual order. Not undoable (layout state). Locked rows not draggable. Show insertion indicator while dragging. `#` reflects order after Hide Shy.
- Group scopes have independent order maps. Tooltip/status on drag: “Display order only — node graph decides compositing.”

### 3.4 Parameter tree projection

1. **Pages → groups, KnobGroups nested** via `getParentKnob()`; hide Natron bookkeeping pages (`Node`, `Settings`, `Info`, toolbars, Extra bookkeeping). A page with only one visible group child and no direct properties is flattened.
2. **Every visible non-structural knob becomes a property row** (numeric, int, bool, choice, string, file, colour, gradient, path, table, parametric, etc.). Animation capability only decides stopwatch availability. Pages/groups/separators/buttons are structural. Hide secret (`getIsSecretRecursive`, unused default-secret metadata). Secret changes refresh.
3. **One row per Natron knob** (AE property): multi-dim knobs show per-dimension value cells (X/Y, R/G/B/A…); stopwatch and key diamonds apply to all dimensions unless a per-dimension subrow is chosen. A small disclosure exposes dimension subrows, auto-opened when dimensions have divergent keys/expressions.
4. **Special values:** read-only summary/truncated label for strings/files/tables/parametric curves; no inline edit in round one except expression fields; “Open Settings” in context menu. Non-animatable knobs show without stopwatch.
5. **Empty parameter tree:** node with no visible knobs still gets layer row with empty expansion (no placeholder).
6. **Default collapse:** layers/groups start collapsed, animation never auto-opens; open keys survive rebuilds/scope navigation; search/reveal override temporarily and restore on clear. All layer rows always render regardless.
7. Projection is a pure function of `(scope snapshot, open sets, search, reveal modes)` for unit tests.

### 3.5 Timing model, active range and moving layers with their keys

**Active range storage = node Lifetime** (accepted): `enableNodeLifeTime` + `nodeLifeTime [first,last]` inclusive.

**Display**
- Lifetime off → bar spans full current project range `[projectFirst, projectLast + 1)` (half-open display; not stored). Lifetime on → bar `[first, last + 1)`.
- Out-of-project parts paint in dimmed outside-project zone; view can overscroll to cover active ranges and keys outside project bounds. Changing project frame range does not clamp stored Lifetime; lifetime-off bars follow project range.
- Duration = Out − In in frames; In/Out/Duration columns editable numerically in M4.
- Keys always drawn at actual project frame. Keys outside bar remain and draw dim/hollow; range edits never hide/delete keys. Key at T is inside if In ≤ T < Out.
- Eye/Disable is independent of Lifetime. Lifetime active & current frame outside → node disable/pass-through (existing Natron behavior); bar still shows range. Manual Eye-off dims row/bar.
- Range editing clamp min one frame between In/Out. Active range can extend beyond project bounds (D7); view supports overscroll; out-of-project area dimmed.

**Editing**
- **Trim In/Out** (bar ends or numeric): changes only active range; min one frame. Trimming Group bar does not edit child nodes. Multi-selection trims each layer from own edge, clamped at min one frame.
- **Body drag** (whole bar) moves layer in time and **carries all keys**:
  - delta = whole frames computed from accumulated pointer movement measured from pointer (EffectCraft technique, no stickiness). Active range shifts by delta; if Lifetime off, it is enabled with initial full-project bounds before shifting. Keys shift by delta.
  - **All keys:** every curve of every dimension of every knob on node shifts by whole-frame delta (including hidden/secret knobs/dimensions); values/interpolation unchanged; subframe offsets preserved; relative spacing/order preserved so no collision on same curve.
  - **Group layer body drag:** recursively shifts every descendant node's keys and all descendant Groups' keys by the same delta, and descendant Lifetime ranges? *Key requirement is keys; active ranges of child nodes do NOT shift* (child layers keep their own in/out; parent lifetime window moved). Keys inside shift so internal animation moves bodily. (Parent Group's own keys and Lifetime range shift.)
  - Static knob values unchanged. Expression text unchanged; curves under expressions shift. Non-keyed time behaviour (particles/simulations, Read source frame mapping, Retime/TimeOffset nodes, OFX time-dependent internals, Python expressions reading `time`) does **not** shift — documented first-round limitation of project-time model.
  - Node shared by branches: keys move for node everywhere (node timing shared).
  - Multiple selected layers: move every selected node (+ Group subtrees) by same delta. No hard project clamp (D7).
  - Shift-drag snaps dragged bar edges to CTI, other layers' bar ends, visible keys on other layers, project bounds within 8 px. The moving layer's own keys are not targets. Keys do not snap independently in body drag.
  - Reset Active Range (context menu / header action) disables Lifetime and restores full project range; keys/expressions unchanged.
- **Not copied in round one:** stretch, reverse, time remap, slip, source-extent ghost, render-time layer time, footage-source-relative alignment. Engine-level layer timing deferred.
- Out-of-range behavior remains Natron pass-through (D1).

**Cmd/undo payload** for body move snapshots old/new Lifetime flag/range, old/new keyframe sets (times + all curve data) for affected curves, new delta. Merge during drag by session ID: `_old` stays at drag start, `_new` accumulates delta. Trim/range command analogous without keys.

### 3.6 Sub-timeline scopes for Groups

- **Opening:** Group layer row has open indicator/chevron; double-click Group row/bar opens its internal timeline (ordinary non-Group nodes double-click name/row opens Settings; rename via Enter/F2/context menu). Breadcrumb `Project › Group`, ancestor crumbs/Up return preserving previous scope state. Deleted open Group pops to nearest existing ancestor; undo-recreated path does not auto-jump.
- **Contents:** internal nodes of NodeGroup are layers; GroupInput/GroupOutput/internal helpers excluded; nested Group is one layer and opens deeper.
- **Shared time:** all scopes use project timeline/current frame/frame range; CTI global; any scope update refreshes viewers.
- **Per-scope state:** outline computed/manual order, open layer/group sets, Hide Shy, scroll/zoom (memory while navigating; persisted M4), selected layer (NodeGraph selection naturally per group), composition marker deferred.
- **Selection sync per scope:** scope NodeGraph = `scopeContainer->getNodeGraph()` (root via `Gui::getNodeGraph()`; group via NodeGroup's graph). Timeline selects update graph; graph changes update timeline. If graph absent (loaded group not previously opened), either request/create it via same path as `Gui::createGroupGui` (no duplicate tabs) or keep pane-local selection until it exists. Use added `selectionChanged()` signal.
- **Group layer in parent:** Lifetime, Eye, Solo, label, colour live on parent row. Parent bar trim limits Group output only. Parent body drag shifts parent's own keys + Lifetime range and recursively every descendant node's keys, not their Lifetime ranges. Parent Trim does not touch children.
- **Sub-timeline edits** affect that Group wherever used; undo/selection follow scope.
- **Solo within scope:** Solo only works when active viewer is in the same NodeCollection as the node; see §3.8.
- **Precomp nodes** opaque one layer; no scope in round one.

### 3.7 Row/selection model

- **Layer selection** = active scope NodeGraph selection synced; click/Cmd/Shift selection; locked layers unselectable; selecting a Group and pressing Enter/F2 renames; double-click opens Group or Settings.
- **Key selection** = set of `{scopeKey, nodeKey, knobName, dim, time}`; independent of layer selection. Plain graph click clears key selection; Shift/Cmd adds; marquee selects keys on visible/expanded rows; Delete removes keys only. Selecting keys doesn't select layers.
- **Scope navigation** preserves prior scope selection via its graph; entering Group selects nothing automatically.
- **Row cursor** separate from selection; Up/Down moves active row.
- **Manual visual order** vector per scope canonicalized against node keys; no undo.

### 3.8 First-round feature: Solo = active-viewer pin

**Semantics (user-defined, D6):**
- Clicking Solo on a layer connects that node's output to the **active viewer**. Untoggling restores the viewer to its **previously connected node/input**.
- **Writers and Renderer outputs are never affected.** Solo touches only ViewerTab/viewer-nodes in the GUI.
- No node solo flag, no rendering exclusion, no engine `isNodeDisabled` changes, no serialization, no undo stack entry. (The earlier full-render Solo design is discarded.)

**Interaction model (recommended, confirm S1):**
- **Active viewer** = `Gui::getActiveViewer()`; if null, use the scope's last-selected viewer tab/last visible viewer; if no viewer exists, Solo is disabled with tooltip “No active viewer”.
- **State per ViewerTab:** one active solo pin per viewer. Toggling Solo on node N in viewer V:
  - If V has no pin: remember V's current active input (Viewer node input index + connected NodePtr, possibly none) and its A/B side state; connect N to V's Viewer node (or use transient override) and make N the active input; refresh V. Mark N's Solo on in the pane for V.
  - If V already has a pin on A and user solos B: clear A's Solo indicator, move pin to B, **keep the original pre-solo viewer input** as the restore target. Untoggling B restores that original input.
  - Untoggling the pinned node restores the remembered input (reconnect previous node/remove added input as needed, restore active input/side) and clears pin state.
- Multiple ViewerTabs can hold independent pins; the pane's Solo column reflects the active viewer's pin state. When active viewer changes, indicators update; untoggling in another tab still restores its own previous input.
- **Scope constraint:** Natron viewers live in a NodeCollection and connect to nodes in that collection. Solo is enabled only when the node and active viewer belong to the same collection/scope (typically root; also works if a viewer tab is part of the Group scope). Inside a Group sub-timeline with only a root viewer, Solo is disabled with a tooltip; no cross-group wiring and no automatic temporary routing in round one. Confirm if this is acceptable (S1/§9).
- **Connectivity failures:** if node cannot connect to the viewer (cycle, not connectable, viewer input limit), leave viewer unchanged, show a short status message; don't light Solo.
- **Cleanup/robustness:**
  - ViewerTab closed/destroyed while pinned → drop its pin state; no restore needed.
  - Pinned node deleted (undo/redo, graph delete) → restore viewer's previous input if still available, otherwise clear viewer input; clear pin.
  - Project closed/loaded/new → all pins cleared.
  - Active scope/navigating group changes pane indicator with active viewer; no auto-restore unless viewer itself changed.
  - Saving while pinned must not persist the transient pin/connection; reopening shows normal viewer graph. This is a key M0 test.
  - Undo/redo in graph after pin: if previous source node was deleted and undo restores, pin state should point by weak ref/name or restore safely; tests.

**M0 implementation spike:**
- Preferred: a **transient display override** on `InspectorNode`/`ViewerInstance` that renders a chosen node for that ViewerTab without adding a graph edge or touching project serialization. Extend active-input lookup for viewer render only (Writers untouched). No undo stack involvement.
- Fallback: use `InspectorNode` dynamic inputs via `NodeGraph`/viewer connection helpers; save-suppress the transient edge and restore/clean before save, project close and node removal. Must be proven not to leak into `.ntp`, undo or Writer renders.
- Whichever path, expose a small `SoloViewerPinController` (GUI side) with activation/restore and signals for the pane.

### 3.9 First-round features: Cache and Expressions

#### Cache (direct Natron facility)
- **Direct equivalent: yes — global ViewerCache.** `AppManager::getOrActivateViewerCacheSignalEmitter()` emits `addedEntry(time)`, `removedEntry(time, storage)`, `entryStorageChanged(time, old, new)`, `clearedInMemoryPortion`, `clearedDiskPortion`. Existing `TimeLineGui` connects and draws RAM/disk cached line with Settings colors (`getCachedFrameColor`, `getDiskCachedColor`).
- New pane owns `TimelineCacheModel` connecting the same signals while alive (disconnect on destruction). Map frame → storage (RAM/disk); handle added/removed/storage-changed/clears; coalesce repaint of header strip. No engine change.
- Draw thin cache strip in graph header/ruler (RAM vs disk colors), clipped to visible range; same across scopes (cache is global viewer cache). Tooltip/legend “RAM / disk”; clears via existing Natron cache commands trigger model updates. No per-layer cache fiction.

#### Expressions (direct Natron facility)
- **Direct equivalent: yes — per-dimension knob expressions.** APIs in `Knob.h`: `getExpression(dim)`, `setExpression(dim, text, hasRet, failIfInvalid)`, `validateExpression`, `isExpressionValid`, `isExpressionUsingRetVariable`, `clearExpression`, dependencies; serialized in NodeSerialization; existing `SetExpressionCommand`/`EditScriptDialog`.
- **Display:** property row shows `=` accent/indicator when any dimension has expression; underlying key curves/diamonds remain plotted/editable (expression controls evaluated value in Natron). Under the property, expression subrow: single row for one dimension/all dims identical, else one row per dimension labelled by dimension name; first line shown; invalid state styled with error tooltip; rows grow while editing (cap + scroll, EffectCraft-like).
- **Editing:**
  - Add/Edit via Alt-click stopwatch or property menu “Add/Edit Expression…”, or double-click expression row. Inline editor (single-line or multi-line with `ret`); Enter commits single-line, Ctrl+Enter multiline, Esc cancels. Fallback to existing `EditScriptDialog` if inline multiline cannot be embedded cleanly, but inline row is target.
  - Validate with `validateExpression`/`setExpression`; show Python error inline; don't commit invalid text (decide consistent policy; tests). Auto-set `hasRet` for multi-line/return usage.
  - Remove via Alt-click stopwatch/context menu/empty commit: `clearExpression(dim, true)`; underlying static/key values remain.
  - Undo/redo with weak knob refs + old/new text/`hasRet` per affected dim; apply through knob APIs, trigger evaluation/refresh. Adapt/refactor existing `SetExpressionCommand` (currently stores strong ptr) or new safe command on pane stack.
  - Multi-dim knobs: expression row per dimension; menu allows all-dimensions set/clear.
  - Property pick-whip drag UI deferred; typed Natron Python references work. `time` in expression remains project time; moving layer shifts key curves under expressions, not expression text/`time` evaluation.
  - Expression change signals refresh rows; external edits in Settings/Curve Editor stay in sync.

### 3.10 Direct Natron equivalent — answer table

“Direct” = existing Natron facility can back the feature without inventing new semantics; “partial” = only some cases; “none” = deferred/absent or implemented as pane/GUI behavior.

| Feature | Direct Natron facility? | Round-one decision |
|---|---|---|
| Active range In/Out | **Yes** — per-node Lifetime | Used directly; grouped Lifetime fixed. |
| Bar body moves keys | **No direct**; GUI command shifts curves | All curves/ranges on node; recursive through Group keys. |
| Solo | **Yes for viewer switching** — InspectorNode active inputs/ViewerTab; no render solo feature | **Viewer pin only** using InspectorNode/transient override; untoggle restores previous; Writers untouched. |
| Cache strip | **Yes** — global ViewerCache signals | Cache model + ruler strip. |
| Expressions | **Yes** — per-dim Python expressions, validation, dependencies, dialog/undo | Rows, indicator, inline add/edit/remove, validation, undo. Pick-whip drag UI not direct (deferred). |
| Node Group sub-timeline | **Yes** — NodeGroup + own NodeGraph | Breadcrumb scope navigation + selection. |
| Marker timeline feature | **No** — TrackMarker unrelated | **Deferred** (not round one). |
| Eye/Video | **Yes** — node `disable` knob (pass-through) | A/V Eye switch. |
| Lock / Shy | **No engine lock** | Pane-local state (lock blocks pane selection/edit; shy hides with Hide Shy); doesn't lock node graph. |
| Label colour | **Yes** — NodeGui color | Swatch/bar colour. |
| Comment | **Partial** — node extra label | Optional Comment column. |
| Stopwatch/keys/interpolation | **Yes** — knob curves/signals | Timeline UI + commands. |
| Graph editor (value graphs/handles) | **Yes, as existing separate Curve Editor pane** | **Not in this pane (excluded by user).** Use Curve Editor. |
| Pick-whip drag / property linking UI | **Partial** — knob slaves/expressions exist, no drag UI | Typed expressions only round one; pick whip deferred. |
| Source extent / slip | **Partial** — Reader knobs, Retime/TimeOffset for specific branches | Deferred. |
| Stretch/reverse/remap/layer time | **No generic layer timing** | Deferred engine project. |
| Audio / waveform switch | **No layer A/V model** | Deferred. |
| Blend Modes / Preserve Transparency | **No layer switch** — Merge inputs/modes | Not copied. |
| Parent transform / Track Matte pick whip | **No layer links** — Transform/Merge graph/expressions | Not copied. |
| Collapse / Quality / Fx / Frame Blend / Motion Blur / Adjustment / 3D switches | **No generic layer equivalents** | Not copied. |
| Work area | **No** (project frame range only) | Deferred. |

### 3.11 Fidelity matrix

Legend: **R1** = first round M0–M4; **M5** = optional follow-up; **Deferred** = needs separate engine/compositing project; **Excluded/Not copied**.

| EffectCraft / AE element | Natron mapping | Status |
|---|---|---|
| Always-present layer rows | All layer-worthy nodes in active scope | **R1** |
| Twirl property tree pages/groups/knobs | Knob tree projection | **R1** |
| Static properties shown without stopwatch | All visible knobs, stopwatch if animatable | **R1** |
| Label, #, Name, Comment, type icon, In, Out, Duration, Keys columns | Node colour/label/plugin; extra-label comment; derived values | **R1** (inline In/Out edits M4; Comment optional) |
| A/V Eye, Solo, Lock | disable knob, viewer pin controller, pane lock | **R1** |
| Switches column | Shy only | Shy **R1**; other switches deferred/not copied |
| Selection/multi-select/keyboard nav/rename/label menu/context menus | Scope NodeGraph sync; inline name; node colours | **R1** |
| Double-click precomp opens comp timeline | Double-click Group opens sub-timeline | **R1** for Group; Precomp scope not planned |
| Bar range, trim, reset, snapping | Lifetime + commands | **R1** |
| Body drag moves range + all keys (+ Group subtree keys) | `MoveLayerCommand` | **R1** |
| Source ghost/slip/stretch/time remap | Not generic | **Deferred** |
| Ruler/CTI/scrub/zoom/fit/pan/playback paging | Project timeline | **R1** |
| Cache strip RAM/disk | ViewerCache signals | **R1** |
| Composition/layer markers | No native | **Deferred** by user |
| Stopwatch/key navigator/diamonds/add/remove/delete | Knob curves | **R1** |
| Key drag/marquee/interpolation/copy-paste | Key selection + commands | Drag/marquee/delete **R1**; interp/copy-paste **R1 M4** |
| Inline numeric value scrub/type | Knob commands | **R1 M4** (read-only values before) |
| Expressions: indicator/rows/inline editor/add/remove | Natron expression engine | **R1** |
| Search, collapse/reveal U/UU, twirl-selected | Pane model/actions | Search/twirl **R1**; reveal shortcuts M4 |
| Columns show/hide/resize/reorder, Fit Selection | Custom columns | hide/resize **R1**; reorder M4 |
| Visual row drag reorder | Pane order state only | **R1 M4**, persisted, not undoable |
| Graph editor overlay | Existing Curve Editor pane | **Excluded here** — use Curve Editor |
| Work area, waveforms/audio, blend/preserve/parent/matte, collapse/quality/fx/frame blending/motion blur/adjustment/3D, stretch/slip/remap, Quick Offset | No truthful equivalent | **Deferred/Not copied** |

---

## 4. Architecture

### 4.1 Components and suggested files

Under `Natron/Gui/` unless noted:

```
LayerTimeline.h/.cpp             Pane (PanelWidget): registration, scope navigation/breadcrumb,
                                 header, splitter, owns model/views/undo stack, actions.
LayerTimelineScope.h/.cpp        ScopeKey (root or Group path), scope stack, per-scope UI state
                                 (open sets, manual order, scroll/zoom, hide-shy, lock/shy).
LayerTimelineModel.h/.cpp        QObject: node snapshots for active scope, row projection, search,
                                 layer/param/key selection, time map, cache/expression state hooks.
LayerTimelineColumns.h/.cpp      Supported columns, visibility/order/widths/x-layout shared by views.
LayerTimelineTypes.h             Row, NodeKey, ScopeKey, ParamKey, KeyRef, enums.
LayerTimelineOutline.h/.cpp      Left custom-painted view (single inline editor only when active).
LayerTimelineGraph.h/.cpp        Right custom-painted time view (ruler, cache strip, bars, keys, CTI,
                                 playhead paging, marquee).
LayerTimelineCache.h/.cpp        TimelineCacheModel connected to CacheSignalEmitter; frame→RAM/disk.
LayerTimelineSolo.h/.cpp         SoloViewerPinController: per-ViewerTab pin state, activate/restore,
                                 active-viewer tracking, cleanup; calls viewer/InspectorNode APIs.
LayerTimelineCommands.h/.cpp     QUndoCommands for range/move/keys/expressions/rename/colour/flags.
```

Engine/GUI touch points (minimal):
- `Engine/Node.{h,cpp}`: Lifetime grouped fix/helpers; maybe range cache invalidation. No solo fields; no marker fields.
- `Engine/OfxImageEffectInstance.cpp` only if duration fallback needed.
- `Engine/Project.{h,cpp}`, `Engine/NodeGroup.{h,cpp}`, `Engine/Node.h/.cpp`: node-collection structure notifications; connection change hook for scope graph if needed.
- `Gui/NodeGraph*.{h,cpp}`: `selectionChanged()` signal; group graph lookup/create helper if needed.
- `Gui/ViewerTab*`, `Gui/ViewerInstance*`, `Engine/Node.h InspectorNode`/`ViewerInstance`: transient solo display override (M0 spike; preferred) or expose viewer input connect/restore helpers.
- `Gui/ViewerTab`/`Gui`: active viewer activation notifications for indicators.
- `Global/Enums.h`: new seek reason.
- `Gui/GuiPrivate.*`, `Gui/Gui05.cpp`, `Gui/TabWidget.*`, `Gui.h`: create/register/move pane.
- `Gui/Gui.pro`: list new files (CMake glob picks automatically after reconfigure).
- **No** engine serialization format changes for round one; **no** Shiboken/Python bindings in round one.
- **No** new graph-editor mode; Curve Editor stays untouched.

### 4.2 Data flow and invariants

```
Natron: Project/NodeGroup scope, Nodes, Knobs/Curves, Lifetime, TimeLine(frame),
        NodeGraph(selection), ViewerCache, NodeGui, ViewerTabs/InspectorNode(viewer input)
      ▲ writes only via commands/engine setters (except Solo viewer pin via SoloViewerPinController)
      │ signals/state
┌─────┴──────────────────────────────────────────────────────────────────────┐
│ LayerTimeline pane → ScopeStack → LayerTimelineModel                      │
│   rows/key caches, layer/param/key selection, time map, cache model,      │
│   expression summary, Solo indicator tied to active viewer pin             │
└─────┬───────────────────────────────┬──────────────────────────────────────┘
      │ rows/keys/cache/selection     │ same + CTI/cache
 OutlineView ◄── shared row list ──► GraphView
```

- Views read-only over model state except single inline editor; interactions become commands/requests. Commands mutate Natron, signals update model/views.
- Only active scope materialized; ancestors keep lightweight scope state (open sets/order/zoom). Scope switch saves view state, selects container, rebuilds.
- Engine refs: weak `Node`/`Knob`; selections keyed by ScopeKey+NodeKey+names; revalidate on access. Undo commands hold no raw model/view pointers.
- GUI-thread mutations; curves read via `getKeyFrames_mt_safe`/copies; knob batches with `beginChanges/endChanges`.
- Drag previews: view shows proposed state; merged commands pushed live during drag (EffectCraft-like); Esc cancel/focus loss commits or reverts per gesture definition in M2.

### 4.3 Row, scope and selection model

- **ScopeKey:** empty/root + weak Project, or fully-qualified Group script-name path + weak NodeGroup. Container accessor returns Project/NodeGroup.
- **NodeKey:** script name within container + weak Node; display name plain label (strip rich text).
- **Row kinds:** `Layer`, `ParamGroup`, `Param`, `ParamDim`, `Expression`. Row fields: kind, nodeKey, knobName, dim, depth, height, open/expandable, searchHit. Layer rows always first; expanded parameters follow.
- **LayerSnapshot:** node ref, plain label, colour, plugin/icon, disable, lifetime/range, shy/lock (pane), visible knob tree labels/groups/dims/animatable/expressions; key summary lazy.
- **Search/reveal:** query matches layer label/plain name and knob/page/group labels; matching paths open temporarily; clear restores stored open sets; U/UU reveal modes M4. Manual order maintained in results. Empty result hint.
- **Layer selection:** authoritative scope NodeGraph selection when available, mirrored in model; click row → graph select; graph signal → model update; sync guard. Entering scope loads graph selection. Solo indicators separate from selection.
- **Key selection:** `KeyRef` set; independent. `focusedParam`/active key state for keyboard/copy.
- **Manual order:** vector NodeKeys per scope; canonicalize against nodes; unknown pruned; new append; not undoable.
- **Solo pin UI state** queried from SoloViewerPinController for active viewer; not part of project.

### 4.4 Painting, layout and performance

**Layout**
- Pane vertical: breadcrumb/header (fixed), horizontal splitter (Outline | Graph + scrollbars), no bottom footer needed beyond graph scrollbars/time controls. One shared vertical scrollbar; graph horizontal scrollbar; splitter persisted.
- Header/breadcrumb: clickable `Project › Group A › Group B` + Up; right side current-time field (frame/timecode, click type, Ctrl/Cmd toggle format), search, Hide Shy, Fit, overflow menu.
- Columns round one: A/V (Eye, Solo, Lock), Label, #, Layer Name, Comment, Keys, Switches (Shy), In, Out, Duration. Default: A/V, Label, #, Layer Name, In, Out, Duration; optional Keys/Switches/Comment. No Modes/Parent/Stretch columns (no truthful equivalents). M4 column config.
- Property rows: group rows (twirl, label); knob rows (stopwatch, name, per-dim value cells, expression indicator, key navigator when animated); dim subrows; expression rows. Value x-origin shared like EffectCraft.
- Row height from font metrics/UI scale (~22 px default); expression rows grow up to 8 lines or dragged height.
- Time map: `x = graphLeft + pad + (frame − visibleStart) × pxPerFrame`; shared by ruler/cache/bars/keys/hit tests. Fit fits project range; overscroll covers out-of-project active ranges/keys. Wheel scroll, Ctrl/Cmd+wheel zoom at pointer, Shift+wheel horizontal. Horizontal scrollbar frames; outline clips/elides; splitter resizes outline.
- Ruler adaptive ticks/labels (frame/timecode per Natron setting/header toggle M4). Playback paging keeps CTI visible (toggle default on). CTI handle/full-height line.
- Cache strip: thin 4–6 px RAM/disk colors above/below ruler ticks; background outside project dimmed.
- Bars: rect In→Out clipped, node-colour muted fill, selected outline, dimmed when Eye is off (Lifetime active simply bounds the bar), cursor resize in trim zones. Layer markers absent (deferred).
- Keys: cached glyph pixmaps by interpolation/state/DPR; only visible x-range and expanded rows; draw with `QPainter::drawPixmap`/batched shapes. Expression rows don't hide keys.
- Inline editor: one child editor at a time (QLineEdit for rename/search/numeric; multiline widget for expression), destroyed on commit/cancel.

**Perf**
- Row list cached per scope; rebuilt only on structural/open/search/order changes; knob/value/key changes update affected caches/rows. Key arrays sorted by project time (no layer-time projection needed).
- CTI/cache playback repaint should avoid re-laying-out outline text (repaint graph strip or use update rects; never rebuild rows).
- Menus on demand; lookups by key/map not linear.
- Targets: 500 collapsed layers scroll <16 ms on dev machine; 5,000-layer project interactive; 100 open layers/2,000 visible keys <16 ms; no CTI tick rebuilds.

### 4.5 Undo/redo commands

Pane registers own `QUndoStack` with Gui; commands hold weak refs + before/after state; call engine APIs for mutation to keep signals/caches correct; notify model via signal/cache. Solo pin is not undoable.

| Command | Effect | Undo data/notes |
|---|---|---|
| `SetLayerRangeCommand` | Lifetime enabled+`[first,last]` for one/many nodes (trim/numeric/reset) | old/new per node; begin/endChanges; invalidate caches; merge drag ID. Reset = lifetime off. |
| `MoveLayerCommand` | body drag: shifts range + all curves/dims of node and recursively all descendant Group keys by delta | old/new Lifetime, old/new key sets/time per curve for node + descendants; merge drag ID keeping original before-state; skip missing nodes; batch holder changes |
| `SetNodeDisabledCommand` | Eye/Disable knob | old/new; clear caches |
| `SetLayerColorCommand` | node color | old/new RGB |
| `RenameLayerCommand` | node label | old/new; keys unaffected |
| `SetPaneFlagCommand` | lock/shy toggles (pane-only) | old/new; may be persisted; not engine |
| Visual order reset/drag | **not undoable** layout | pane state; Reset Layer Order via menu |
| `ToggleAnimationCommand` | stopwatch on/off for knob (all dims or selected dim): on adds key at CTI with current evaluated value; off sets current-time evaluated value static, removes keys | old/new static values + key snapshots; hold-only; expressions untouched; non-animatable no-op |
| `AddKeyCommand`/`RemoveKeysCommand` | diamond toggle/add key; delete key selection | per-curve before/after; setKeyFrame/deleteValueAtTime; project time |
| `MoveKeysCommand` | drag selected keys by whole frames | before/after per curve; handle collision with unselected key at target (reject/move policy, snapshot); merge drag ID |
| `SetKeyInterpolationCommand` | change selected keys' interpolation | old/new per key |
| `PasteKeysCommand` | copy/paste keys at CTI/offset | clipboard plain times/values/dims; compatible dims; replaces target times |
| `SetKnobValueCommand` | inline numeric scrub/type M4 | old/new per dim at CTI; animated → set/replace key; static → value; merge scrub ID |
| `SetExpressionCommand` | add/edit/remove expression on knob/dim | weak knob, dims, old/new text + `hasRet`; validate; evaluate/refresh; adapt existing command |
| `RemoveExpressionCommand` | clear expression via Alt-click stopwatch etc. | can share SetExpression with empty text; test `clearExpression` result |

Command implementation notes:
- **Key snapshots:** copy affected curve dimensions before/after (time/value/derivatives/interpolation) and restore via `cloneCurve`/knob APIs inside holder begin/endChanges; existing `DS*`/`DSPasteKeysCommand` demonstrate APIs.
- **MoveLayerCommand recursion:** enumerate all knobs/curves on node and descendants via `NodeGroup::getNodes()` recursive; shift every key time by whole-frame delta; only captured nodes; GroupInput/Output have no keys. Expressions unchanged.
- **Merging:** constant `id()` per type + drag session ID; `_new` updated, `_old` fixed; first push only on real change; one command per multi-select gesture.
- **Solo pin** uses separate controller, not this stack.

### 4.6 Engine/GUI integration details

1. **Lifetime fix/helpers:** reorder checks in `Node::isNodeDisabled` so lifetime applies inside groups/IO; effective disable = manual OR lifetime outside OR container disabled. Helpers read/write range; invalidate caches.
2. **Cache invalidation:** test setting Lifetime knobs refreshes viewer/Writer/RoD cache; add `Node::onLayerRangeChanged()` if generic knob path doesn't invalidate.
3. **Node structure notifications:** add hook in NodeCollection add/remove/clear so Project/NodeGroup (QObject) emit structure-changed; cover undo/redo/paste/group operations/load; model listens for active scope.
4. **Scope & NodeGraph selection:** active scope container lookup; root `Gui::getNodeGraph()`, group NodeGroup::getNodeGraph(); add signal to NodeGraph emitted from all selection mutation paths; connect/disconnect on scope switch. Ensure group graph creation matches `Gui::createGroupGui`, no duplicate tabs; fallback pane-local if absent. Invalidate model if group deleted.
5. **Solo viewer pin (M0 spike → M2 build):**
   - Use `Gui::getActiveViewer()` (fallback scope's last-selected viewer tab; none → disabled).
   - Preferred: add transient display override support in Viewer/InspectorNode so ViewerInstance renders chosen node for that ViewerTab without changing Node graph inputs, undo stack, Writers, or serialization. M0 evaluates whether `InspectorNode::setActiveInputAndRefresh` can be driven with a virtual input or a small `ViewerInstance` override field.
   - Fallback: connect node to InspectorNode dynamic input, set active; track and remove on toggle/cleanup; save suppression and tests that project `.ntp` has no transient edge. Choose only if preferred is invasive.
   - Controller records per-ViewerTab pin `{node weak ptr, previous active input node weak ptr, previous input index/side, added input index if any}`; one pin per viewer; restore on toggle, node deletion, viewer close, project change. Gate by node collection == viewer node collection. Emit `soloPinChanged(ViewerTab*)`; pane updates Solo column for active viewer.
   - Verify with Writer/Renderer that Solo changes no output. No undo command, no project dirty (unless viewer input normally dirties project; transient override avoids this).
6. **Cache strip:** model connects `getOrActivateViewerCacheSignalEmitter` as `TimeLineGui::connectSlotsToViewerCache`; handle signals with correct storage (added → RAM unless storage-changed; remove/storage clear). Repaint header strip coalesced; disconnect on destroy. Same cache all scopes.
7. **Expressions:** read APIs; edit via SetExpressionCommand-style with validation; refresh rows on knob expression signals (inspect available signals in `KnobSignalSlotHandler` / `KnobGui`; if none connected, refresh on model timer/after command and value changes). Test invalid handling, multiline/dimensions, undo.
8. **Knob list changes:** fingerprint visible knob names/parents/dims per layer while visible (500 ms timer); rebuild layer on mismatch; immediate on structure signals.
9. **Seek/playhead:** new seek reason; `timeline->seekFrame(frame,false,nullptr,reason)` from ruler/entry; listen `frameChanged/frameAboutToChange`; coalesce drag; page during playback if enabled.
10. **Playhead/viewer activation:** listen to ViewerTab activation (`Gui::setActiveViewer` path or ViewerTab focus events) so Solo icons/active viewer update; timer fallback.
11. **Pane creation/registration:** `GuiPrivate::createLayerTimelineGui()`, hidden, label/script name, register tab; add call in Gui05 sequence; add move-here slot/menu near Dope Sheet; Gui getter; no Shiboken exposure.
12. **Settings/theme:** reuse Dope Sheet/timeline/cache colors; internal fallback palette; font metrics/DPR for scale. Optional dedicated settings later.
13. **Build:** add files, Gui.pro list, CMake reconfigure; AUTOMOC for Q_OBJECT headers; no new libs.

### 4.7 Persistence

- **Engine project data:** no new round-one fields. Lifetime, disable, label, colour, keys, expressions already serialized by existing Natron mechanisms.
- **Solo:** transient per ViewerTab session state, never serialized; must not leave transient viewer inputs in saved `.ntp`; cleared on project close/load.
- **Pane/UI state:** per-scope manual order, open layers/groups, Hide Shy, lock/shy, scroll/zoom/active scope; pane columns widths/order/visibility, splitter, paging toggle. Store app-level defaults for columns/zoom in Settings/QSettings and per-project state in `ProjectGuiSerialization` optional default-empty block (version bump) or defer project UI serialization if risky; M4 goal. Old projects load with defaults, deleted group/node keys ignored.
- **Clipboard keys/expressions:** session memory only.
- **Cache:** runtime only.

---

## 5. Interaction specification (round one and M4)

### 5.1 Mouse

| Target | Action | Result |
|---|---|---|
| Breadcrumb crumb / Up | click | switch active scope, restore its pane state |
| Group layer row/bar | double-click | open Group sub-timeline; ordinary non-Group double-click opens Settings; Enter/F2 renames |
| Layer row | click / Cmd / Shift | select/toggle/range; sync NodeGraph; clear keys unless modifier |
| Layer row | drag (M4) | visual reorder unlocked selected rows; insertion indicator; no render effect; not undoable |
| Layer row name | Enter/F2/context | inline rename; Enter/click-away commits, Esc cancels |
| Label swatch | click | colour menu applies to selection/clicked row |
| Eye | click | toggle node disable for selection/clicked row |
| Solo | click | pin selected/clicked node to active viewer; untoggle restores previous viewer input; per §3.8; no Writer effect |
| Lock/Shy | click | pane-local toggles; lock blocks pane selection/edit; shy hides under Hide Shy |
| Twirl | click | open/close layer/group; kept |
| Stopwatch | click / Alt-click / drag across | toggle animation; Alt adds/edits expression; drag applies state to other stopwatches |
| Key navigator | prev/mid/next | seek prev/next key time; mid add/remove key at CTI |
| Expression row | double-click | inline edit; Enter/Ctrl+Enter commit; Esc cancel; error shown |
| Value cells (M4) | scrub / click type | numeric change; animated → set/replace key at CTI; Tab/Shift+Tab moves cells |
| Bar body | drag | move range + all keys (and Group descendant keys) by whole frames; Shift snaps; Esc cancels |
| Bar ends | drag | trim In/Out only; Shift snaps; multi-select trims each |
| Bar/row | right-click | context menu: Reset Active Range, Open Settings/Sub-timeline, rename, colour, etc. |
| Ruler | click/drag | scrub CTI; Shift snaps; auto-scroll at edge |
| Key | click / Shift/Cmd / drag / double-click / Delete | select/toggle/group; drag time with Shift snap; interpolation menu; delete |
| Graph empty | click / drag | clear key selection / marquee keys on visible rows |
| Empty outline | click | clear layer selection |
| Column divider (M4) | drag / double-click | resize / autofit Name |
| Column header (M4) | right-click / drag | show/hide/reset/reorder supported columns |
| Splitter | drag | resize outline/graph; persisted |
| Wheel | plain / Shift / Ctrl or Cmd | vertical / horizontal scroll / zoom at pointer |

Bar double-click vs rename policy finalized in M2: Group row/bar double-click opens; ordinary layer double-click opens Settings; Reset Active Range via context menu/header; rename Enter/F2/context. Tooltips document.

### 5.2 Keyboard (pane focus)

Registered via Natron shortcut system/actions so no clash with global keys; text/dialog/search editors keep their keys.

| Key | Action |
|---|---|
| Up/Down | row cursor; Shift extends layer selection |
| Left/Right | collapse/expand; parent/child navigation |
| Enter/F2 | rename selected layer or edit selected key? v1: rename layer / activate inline edit on focused row |
| Backspace/Delete | delete selected keys only |
| Ctrl/Cmd+Z / Shift+Ctrl/Cmd+Z | pane undo/redo |
| Ctrl/Cmd+C/V | copy/paste selected keys at CTI (M4) |
| Ctrl/Cmd+A | select visible keys (graph focus) or selectable layers (outline focus) |
| K/L/Z/R/C/H/X (M4; keys/graph focus, verify Natron conflicts) | Constant/Linear/Smooth/Catmull-Rom/Cubic/Horizontal/Break interpolation |
| U / UU / Ctrl/Cmd+` (M4) | show animated / modified properties / twirl selected layers |
| F (M4) | fit selection |
| Space | Natron play/pause |
| Esc | cancel inline edit/drag; clear search when focused; else clear key selection |

### 5.3 Header, search, columns

- Search filters layers/properties/groups; matching paths open temporarily, clearing restores; × button; Esc in field clears; no-hit hint.
- Hide Shy: shy rows hidden, `#` recalculated; per scope.
- Default columns as §4.4; A/V includes Eye, Solo, Lock. M4 columns show/hide/resize/reorder supported ones only; Name permanent.
- Solo icons reflect active viewer's pin; non-pinned Solo buttons normal; clicking on layer inside Group whose scope lacks active viewer shows disabled tooltip.
- No markers UI (deferred); no graph-editor UI (use Curve Editor).

---

## 6. Milestones (first round = M0–M4)

Rough focused-dev effort including build/test overhead.

| Milestone | Scope | Acceptance | Rough effort |
|---|---|---|---|
| **M0 — Spikes, lifetime fix, Solo viewer spike** | Fix grouped Lifetime bug + truth-table tests. Spike Lifetime cache invalidation and OFX duration. Spike Solo viewer pin: active viewer lookup, transient override vs InspectorNode connection, restore previous input, no Writer effect, no `.ntp` pollution, node/viewer/project cleanup, group-scope gating. Confirm group NodeGraph lookup/creation + selection signal plan. Prototype CacheSignalEmitter model. Confirm S1 and remaining details. | Findings written; failing tests capture grouped lifetime and any viewer pin leak; chosen Solo implementation path clear. | 2–4 days |
| **M1 — Read-only shell with scopes, cache, expression rows, Solo state** | Pane registration; scope stack/breadcrumb; root+group scopes; all layer-worthy nodes + knob-tree rows; twirl; custom outline/graph paint; ruler/CTI/zoom/pan/overscroll/fit; bars; key diamonds read-only; expression indicators/rows read-only; cache strip; selection sync with scope NodeGraph; Solo indicators (click wiring may land M2); column layout; perf fixture. | Real projects: all layers/params listed regardless animation/settings; Group double-click opens sub-timeline & back preserves state; root/group selection sync; expression rows and cache strip update; 500-layer scroll target holds. | 7–10 days |
| **M2 — Range editing, key-carrying bar, Solo viewer pin, switches** | Lifetime helper/range commands/undo; bar trim/reset; `MoveLayerCommand` body drag shifts all curves and recursively Group descendant keys, merge/undo; snapping; overscroll; SoloViewerPinController + Solo column behavior/cleanup/active viewer updates; Eye/Lock/Shy; cache model final; selection edge cases. | Trim changes render lifetime in viewer/Writer; body drag moves layer keys (+ Group subtree keys), undo exact; Solo connects node to active viewer, untoggle restores previous node, Writers unchanged, no serialization artifact; cleanup tests pass; grouping lifetime works. | 5–8 days |
| **M3 — Property, key and expression editing** | Stopwatch; key add/remove/diamond; key drag/delete/marquee; key navigator; interpolation menu; expressions inline add/edit/remove + validation + undo; rename inline; colour menu; search/reveal basics; context menus; knob signal wiring; knob-list reconciliation; scope state memory; command completion. | Create/toggle/move/delete keys from pane; Settings/Curve Editor/viewers/undo consistent; expressions evaluate per dim, invalid shows error, undo restores; rename/colour sync; Solo/cache operations don't interfere; stale node/knob safety. | 7–10 days |
| **M4 — AE-feel polish & persistence** | Numeric inline value scrub/type (scalar/vector, animated→key at CTI); key copy/paste + interpolation shortcuts; column hide/resize/reorder; Fit Selection; U/UU/twirl-selected; visual row drag reorder per scope + reset order; persistence of per-scope UI/columns (project GUI/settings); breadcrumb state; timecode typing/toggle; accessibility names; tooltips; multiline expression polish; perf pass, glyph batching, CTI-only repaint. | §5 checklist passes; 2,000-key/open-layer target; visual anatomy comparison; visual order persists without affecting render; old/new project UI load; first-round sign-off. | 7–10 days |
| **M5 — Optional follow-up** | Deferred markers (comp/layer, spans, snapping, engine storage/serialization), Read source extent/slip handles, work area/preview range, property pick-whip drag, stretch/time-remap engine project, marker-aware expressions, further solo refinements (e.g. temporary viewer for Group scope), Precomp-node scope only if ever needed. | Separately scoped later. No graph editor overlay (excluded; Curve Editor exists). | TBD |

**First-round total:** roughly 28–42 focused dev-days (~6–8 weeks), to be refined after M0. Main costs are the two custom-painted virtualised views, recursive body-move undo, expression editor, Group scopes and the Solo viewer-pin spike.

---

## 7. Verification and tests

### 7.1 Test layers

1. **Pure C++ unit tests (gtest, QtCore-only if possible):**
   - Scope/model: ScopeKey/NodeKey resolution; computed order; manual order canonicalization/reset; filtering root/Group and boundary nodes; hidden pages/groups/secret/dynamic dims; multi-dim projection; search/reveal preserve state; range/key selection; hit geometry; time map zoom/pan/fit/overscroll; snapping math; virtualization/interval lookup; undo merge math.
   - Timing: Lifetime display/half-open bounds, min one frame, reset, trim offsets; body move delta; recursive Group descendant enumeration; keys-out-of-range; all-curves shift semantics.
   - Command merge/snapshot helpers; clipboard compatibility.
2. **Engine tests (existing `Tests` target links NatronEngine/QtCore/Python, not NatronGui):**
   - `Node::isNodeDisabled` truth table root/group/nested/parent-disabled/IO/lifetime boundaries/manual; cache invalidation/viewer/Writer refresh; OFX duration spike.
   - Lifetime helper coverage in all scopes.
   - Keys shift/restore across curves/dims; `cloneCurve` snapshot round-trip; expressions affect evaluation not key storage.
   - No new engine Solo/Markers tests (not engine features).
3. **Viewer Solo tests (GUI/QtTest or MCP-driven + unit controller with mocks):**
   - Active viewer selection (last active, fallback, none disabled).
   - Pin remembers previous connected node/input side (including empty viewer); toggling Solo connects N; untoggle restores exact previous active input/node; Viewer refresh called; other viewers unaffected.
   - One pin per viewer; soloing B while A pinned moves pin and restores original on B off; closing viewer; deleting pinned node; deleting previous node; project close/new; save while pinned leaves `.ntp` free of transient edge; node scope differs from viewer → disabled/no wiring; unconnectable node/cycle leaves viewer unchanged; Writer/Renderer output unchanged before/during/after solo; undo stack count unchanged by solo toggle.
4. **Command tests:** range/move/stopwatch/key/expression commands apply/undo/redo/merge/no-op/multi-node/multi-dim/disappearing nodes; MoveLayerCommand with Group descendants; expression invalid/valid/undo; marker absent.
5. **GUI/widget tests:** try QtTest target linking NatronGui/QtWidgets for pure fixture widgets/mouse/keyboard (scope navigation, selection, bar/editor interactions, inline editor commit/cancel, Solo column indicators with fake controller; confirm marker UI is absent). If linking NatronGui/PyGui is too costly, keep logic pure and use Natron MCP bridge (`Natron/tools/mcp`) for scripted GUI smoke + screenshots on fixture projects (empty, chain, Group sub-timeline, large project, expressions, solo, cache while previewing, lifetime before/after). Restart wedged sessions via MCP playbook; explicit local paths, never OneDrive.
6. **Manual visual checks:** anatomy vs EffectCraft, UI scale 100/150/200%, long/deep names, dense keys, Natron dark/light themes, crisp hairlines, cursor affordances, cache strip contrast.

### 7.2 Acceptance scenarios

- **Animation-independent layers:** static generator/Reads/Merge/Transform/filter/Group project: all rows listed regardless; twirl shows visible knobs; Group internals on open; no stopwatch on non-animatable.
- **Sub-timeline navigation:** nested Group A→B; double-click opens; breadcrumb/Up restores root open rows/scroll/order/selection; deleting open group pops safely; loaded group NodeGraph selection sync; no duplicate graph tabs.
- **Bar/key move:** layer with multiple knobs/dims/subframe keys; body drag +10 → Lifetime In/Out, all key times +10, values/interp unchanged; trim later moves keys not at all; Group body drag +10 moves own + all descendant keys; descendant Lifetime ranges unchanged; root shared nodes animate shifted everywhere; undo/redo exact; expressions text unchanged; non-keyed behavior documented.
- **Range render:** Lifetime trim on node/Group changes output at boundaries in viewer and Writer; cache/viewer refresh; grouped lifetime works; saves/loads existing `.ntp`.
- **Solo viewer pin:** graph BG+FG+Merge+Grade+Viewer, multiple viewer tabs: solo FG connects active viewer to FG (not Merge/Grade; no BG); untoggle restores previous viewer node/input (test previous Merge, previous empty, active A/B side). Solo B while A pinned → pin B on, A off, untoggle B restores original. Other viewer tab unchanged. Writer render and render cache outputs identical with/without solo. Close viewer/delete node/project reload cleanup. Save during pin doesn't store transient connection. Group scope solo disabled with tooltip when viewer root; works if viewer in same scope. No undo stack entry.
- **Cache:** preview frames fills strip RAM color; disk transition/clear updates; same across scopes; no fake per-layer cache.
- **Expressions:** add single-line, multi-line with ret, per dimension, all dimensions; invalid shows error and doesn't corrupt; undo/redo; rows/indicator update; stopwatch/keys coexist and expression removal restores key evaluation; external edits sync.
- **Keys/stopwatch:** on/off, multi-dim, add/remove, key drag/merge, delete, marquee, interpolation, copy/paste, navigator, collisions, undo.
- **Visual order:** drag reorder reorders outline and persists per scope; render/viewer unchanged before/after; reset order; new nodes append; #/Hide Shy correct; Group scope independent.
- **Robustness/perf:** 500-layer/5,000-layer/100-open-2,000-key fixtures; playback paging; CTI repaint not rebuilding rows; undo stack with deleted nodes/knobs; project load/switch; cache/solo cleanup.

### 7.3 Build/verification reference

- MSYS2 MINGW64 per `Natron/CLAUDE.md`; reconfigure `Natron/build-qt6` (`cmake .. -G "MinGW Makefiles"`), `mingw32-make -j2`, run `build-qt6/App/Natron.exe`, stage via `build.cmd 06-install`.
- `Natron/Tests` gtest target linked to NatronEngine/QtCore/Python/openMVG; use for engine/model pure tests or add second target for QtWidgets/Gui if justified. Verify script (`07-verify`) does not appear to run Tests; run ctest/test exe explicitly.
- Headless render Writer checks for Lifetime before/after solo via NatronRenderer/MCP; GUI smoke via MCP. Use explicit local paths, never OneDrive.

---

## 8. Risks and mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| Solo viewer pin pollutes graph/undo/save or misses restore | Viewer stuck on solo node, project file changed, undo weirdness | M0 spike for transient override; controller with previous-input snapshot; test save/close/delete/theme; no undo stack usage; no engine render flag. |
| Solo cross-scope/active viewer mismatch | Click does nothing or wires across group incorrectly | Gate on node collection == active viewer's collection; clear disabled tooltip; tests root/group; fallback active viewer resolution documented. |
| Simultaneous/multiple viewer pins confusing | Wrong viewer restored/indicator stale | State per ViewerTab, one pin per viewer, indicators for active viewer only; activation signal + tests. |
| Group recursive body move expensive/wrong | Lag or key corruption on large groups | Snapshot curves once, delta preview + merged command, holder batching, benchmark 50-group subtree; tests all dims/subframes/undo. |
| Non-keyed time behavior doesn't move with bar | Simulation/Read/Retime animation stays at project time | Document limitation in tooltip/docs; engine layer-time deferred. |
| Range/keys outside project or full-range moves confusing | Clipped bars/lost visibility | Dimmed outside-project background + overscroll; Fit selection; clear tooltip; Reset Active Range; tests; user confirmed overscroll. |
| Group sub-timeline graph missing/duplicate | Selection sync fails/tabs duplicate | Use Gui::createGroupGui path, lookup by NodeGroup, tests loaded groups; fallback pane selection. |
| Lifetime grouping bug/cache stale/OFX duration | Range edits ineffective/stale/wrong plugin behavior | Fix in M0, truth-table tests, cache invalidation spike, separate knob fallback if OFX duration side effect. |
| Expression invalid/dim/undo bugs | Knob evaluation broken or undo loops | Validate before apply, weak refs, one command for all dims, eval refresh, tests; align with existing dialog semantics. |
| Stale nodes/knobs in undo/key selection | Crashes after delete/undo | Weak refs, revalidate on apply/paint, no raw model pointers in commands, deletion tests. |
| UI perf with big graphs/keys | Laggy scrolling/playback | Virtualized rows/keys, glyph batching, cached summaries, on-demand menus, targets/tests per §4.4. |
| Scope/UI state persistence breakage | Lost layout or old project load issues | Optional default-empty project GUI block or app-level settings; canonical NodeKey filtering; old-file tests; can slip to app prefs if risky. |
| Scope creep (markers/graph editor/other switches) | Delays core | Markers deferred; graph editor excluded; parity matrix guards; no fake controls. |
| Licensing/assets | Compliance issue | Reimplement in C++/Qt; no copied EffectCraft code/networking? (code/assets/fonts/icons); reference only. |
| Build/Shiboken friction | Build breaks | No Shiboken changes; update Gui.pro; CMake reconfigure; test staged install. |

---

## 9. Open confirmations

D1–D10 locked. Remaining details with recommended defaults; none blocks M0.

1. **Solo pin lifetime (S1):** Accept one transient pin per ViewerTab, not saved/not undoable, soloing B in a viewer with A pinned moves the pin but still restores the original pre-solo viewer connection on untoggle, other viewers independent, Solo restricted to nodes in the same NodeCollection/scope as the active viewer (disabled inside a Group sub-timeline unless its viewer is active there)?  
   *Recommended:* yes.
2. **Solo previous-input detail:** If the viewer previously had no connected node (empty viewer), should untoggling Solo clear it back to empty?  
   *Recommended:* yes, restore exact previous state including empty and A/B side.
3. **Numeric values:** read-only display through M3, inline scrubbing/typing in M4 (first-round sign-off includes M4)?  
   *Recommended:* yes.
4. **Precomp nodes:** keep opaque, no Precomp sub-timeline scope; only add if later requested?  
   *Recommended:* yes (not needed).
5. **Markers:** defer fully (no placeholder UI) to optional follow-up; graph editor overlay excluded (Curve Editor used)?  
   *Recommended:* yes; already indicated by user.
6. **Pane label:** `Layer Timeline` acceptable vs another name?  
   *Assumption:* `Layer Timeline`.

---

## Appendix A — Reference map

**EffectCraft (studied at `fac86c5`, v0.27.1)**
- `crates/project/src/layer.rs` — `Layer`, `Switches`, `TrackMatte`, `is_active_at`, `layer_time`, `comp_time`.
- `crates/project/src/props.rs` — `Property`, `PropGroup`, `ParamUi`, `Expression`, `GroupKind`, key evaluation, stopwatch semantics.
- `crates/project/src/comp.rs` — comp fields, work area, layers, markers (markers not copied).
- `crates/project/src/settings.rs` — `Marker` (research only; deferred).
- `crates/engine/src/cmd/layer/timing.rs` — `layer.timing` set/move/trim, moveFrames, slip, arrange; snapping/min one frame.
- `crates/ui-egui/src/panels/timeline.rs` — layout, `build_rows`, `reveal_rows`, `COLUMNS`/`Vis`/`Cols`, layer row/switches/label/name, group/prop rows, values, key navigator/stopwatch/expression rows, key paint/hit/drag/marquee, bars/trim/body drag/quick offset/snap, ruler/work-area/cache, context menus, precomp double-click, perf techniques.
- `crates/ui-egui/src/panels/timeline/marquee.rs`, `tests.rs`; `tests/it/ui_timeline_*.rs`, `ui_keyframes.rs`, `ui_workspace_focus.rs`.
- `docs/agents.md` Timeline shortcuts/commands; `docs/architecture.md`; `docs/ui-parity.md` Timeline row.

**Natron fork (studied at `bed094b8c`)**
- `Natron/Engine/Node.h/.cpp` — Lifetime knobs/accessors, `isNodeDisabled`, disable, labels/colors, signals, `InspectorNode` class (active inputs).
- `Natron/Engine/NodeGroup.h/.cpp`, `Engine/GroupInput.h`, `Engine/GroupOutput.h` — Group/NodeCollection, internal nodes, graph pointer, GroupInput/Output.
- `Natron/Engine/Project.h/.cpp`, `Engine/ProjectSerialization.h/.cpp` — project, frame range, timeline, serialization.
- `Natron/Engine/NodeSerialization.h/.cpp` — node serialization/version macros (no new fields planned round one).
- `Natron/Engine/Knob.h/.cpp`, `KnobTypes.h`, `KnobImpl.h`, `KnobSerialization.h` — knob tree, animation APIs/signals, expressions/validation/dependencies.
- `Natron/Engine/Curve.h/.cpp` — `KeyFrame`, `KeyFrameSet`, curve mutation/lookup.
- `Natron/Engine/EffectInstance.h/.cpp`, `EffectInstanceRenderRoI.cpp`, `OfxImageEffectInstance.cpp` — render/RoD/ROI, disabled handling, effect duration.
- `Natron/Engine/Cache.h`, `AppManager.h/.cpp`, `Gui/TimeLineGui.cpp` — ViewerCache signals/storage, mini-timeline cached bars.
- `Natron/Engine/TimeLine.*`, `Global/Enums.h` — seek/current frame/reasons.
- `Natron/Gui/DopeSheet.*`, `DopeSheetEditor.*`, `DopeSheetEditorUndoRedo.*`, `DopeSheetView.*` — old Dope Sheet model/commands/reader ranges.
- `Natron/Gui/KnobUndoCommand.h/.cpp`, `KnobGui10.cpp`, `KnobGui20.cpp`, `EditScriptDialog.*` — expression undo/dialog/evaluation.
- `Natron/Gui/ViewerTab.h/.cpp`, `ViewerTab30.cpp` (`connectToInput`), `Engine/ViewerInstance.h/.cpp`, `Gui/Gui05.cpp` (`setActiveViewer/getActiveViewer`), `Gui/NodeGraph30.cpp` (`connectCurrentViewerToSelection`) — Solo viewer pin APIs/reference.
- `Natron/Gui/NodeGraph*.h/.cpp`, `NodeGui.*`, `Gui05.cpp` — selection, group graph creation (`createGroupGui`), NodeGui color/label/signals.
- `Natron/Gui/Gui.h/.cpp`, `GuiPrivate.*`, `TabWidget.*`, `RegisteredTabs.h`, `ProjectGuiSerialization.*`, `Gui.pro`, `CMakeLists.txt` — pane registration/move, undo stacks, GUI persistence, build.
- `Natron/Engine/Settings.*` — Dope Sheet/timeline/cache colors.
- `Natron/CLAUDE.md`, `BUILDING.md`, workspace `AGENTS.md`, `ENVIRONMENT.md` — build/verification rules.

## Appendix B — Deferred / excluded / not planned for round one

- **Markers** (deferred by user): composition markers on root/Group scopes and layer markers on nodes; proposed implementation when scheduled would be new Project/Node metadata + versioned serialization + undo commands + ruler/bar flags, snapping, spans/name/comment/colour. Not in M0–M4.
- **Graph editor overlay** (excluded by user): existing Curve Editor is Natron's graph editor; nothing to embed.
- Engine layer-time model: per-node time origin/stretch/reverse/remap/slip; source-extent bars; non-keyed timing that travels with layer.
- Full layer-stack compositing: audio/waveform switches, blend modes, Preserve Transparency, parent transform inheritance, track matte, adjustment layers, layer 3D/motion blur/frame blending/quality/collapse/fx switches.
- Source extent/slip for Readers; work area/preview range; Quick Offset; Essential Graphics; property pick-whip drag UI; waveform rows.
- Precomp-node AppInstance scopes (only if later needed); multi-tab timeline strip.
- Python/MCP automation API for Layer Timeline; custom pane colour settings; full screen-reader accessibility for custom-painted rows.
