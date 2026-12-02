# a6000 Mod Loader — page-row design (generalizing mm_install.py)

Status: **Applications tab row injection implemented and verified live** (2026-12-02) on the
`sony-a6000` QEMU emulator — see "Applications tab: final architecture" below for exactly what
`mods/a6000/mods_menu/mm_install.py`/`mods_menu.c` build and how. The rest of this document
(property-list format, dynamic ProcId allocation, label-pool sizing, page-integration
generalization) is forward-looking design for generalizing this into a full SMOD v2 loader across
more than these 4 specific rows — not yet built; see "Status: resolved vs. still open" near the
bottom. It resolves the open design question left in `tools/native_camera/mlv2/mlv2.h`'s and
`mlv2_guard.c`'s `MLV2_TARGET_ILCE6000` placeholder blocks: whether the a6000's first Mod Loader
milestone reuses the a6400 tab-based hook model, or needs a different install surface. It needs a
different one — this document is that surface.

## Why the a6400 tab model doesn't fit

`tools/native_camera/mlv2/core.c`'s `Ctx`/`V2Ctx` structs own a `tab_node`, `orig_tab5`,
`root_children[8]`, and their own synthetic `pages`/`items` Node tree with a private vtable
(`vtable_bind`) — the whole design assumes the Mods loader **owns a tab** and fabricates its
content from nothing on every `core_before_set_root`/`core_after_refresh`/`core_before_enter`
call. That is specific to the dedicated-tab UX (deferred on the a6000 for now).

The a6000's existing `mm_install.py`/`mods_menu.c` do something structurally different and, for
this body, simpler: they **inject rows into a page Sony's own menu code already owns and renders**
(tree 29, Setup page 6), and intercept value get/set for those rows by hooking **one** shared
vtable Sony's menu framework already calls for every property on every page —
`CmnViewProcessDataMgr` at `viewUnified2.so + 0x452e80` (`VT_AP` in `mm_install.py`). Five slots
(`getValue +0xC`, `isGrayedOut +0x20`, `isValueGrayedOut +0x24`, `isCurrentValueInvalid +0x30`,
`setValue +0x38`) are pointed at handlers that check the call's `ProcId` and either answer it
themselves or fall through to the original method (`mods_menu.c`'s `ours(id)` pattern, repeated in
every handler: `mm_get_value`/`mm_is_gray`/`mm_is_value_gray`/`mm_is_invalid`/`mm_set_value`).

This means Sony's own menu code does **all** the rendering, navigation, and page-dot/scroll
handling for our rows automatically, because they are real nodes in a real page, not a fabricated
parallel tree. No `refresh_rows`/`build_tree`/`menu_switch_view` equivalent is needed. One hook
point instead of three.

## What carries over from core.c unmodified

These functions are independent of the tab-vs-page question and should be reused close to
verbatim in an a6000 core:

| Function | Role |
|---|---|
| `parse_mod` | SMOD v1/v2 header parsing |
| `maps_bases` / `reloc_apply` | `--reloc-layout` relocation (library base diffing against `/proc/self/maps`) |
| `submenu_parse` | `SMNU` submenu table parsing (if submenu mods are in scope later) |
| `scan_mods_in` / `scan_dir` / `already_listed` / `ends_with_mod` / `join` / `base_name` | Directory scan, dedup by filename + CRC |
| `load_code` | `mmap` RWX, copy, CRC check, cache flush |
| `hook_bytes` / `hooks_revert` | Generic byte-patch apply/revert for a `Hook` record (target addr, orig bytes, template) — this is not tab-specific, it is just "patch N bytes, remember how to undo it" |
| `toggle` / `enable_loaded` / `call_entry` | `on()`/`off()` lifecycle |
| `reload_mod` / `process_reload` | Hot-swap one mod's file without a full core reload |

`shim.c` needs **no changes at all** — its job (load `core.bin` from a path, verify header/CRC,
jump to `core_init`, hold three function pointers for the host to call) has no tab/page
assumption; the three function-pointer slots become generic "the shim's three calls" rather than
specifically `before_set_root`/`after_refresh`/`before_enter`. For the page model only one real
entry point is needed (the vtable dispatcher below), so the shim's slot usage shrinks, it doesn't
grow.

## The generalized mechanism

### Property-list format (from `mods_menu.c`, unchanged)

```c
struct mm_prop  { int id, type, val; };   /* sorted by id; the firmware binary-searches them */
struct mm_props { const struct mm_prop *list; int n; };
```
- **Row** (one per mod): `{0: label resid, 0xB: 2 (shows current value), 0xC: 0 (inline popup), 0xE: ProcId}`.
- **On/Off option child**: reuse Sony's **own** stock On/Off property objects
  (`CautionConfig.so + CC_PROPS_ON/OFF`) — `mm_install.py` already does this for PerfFix/PhotonBin;
  a generic On/Off mod needs **no synthesized option props at all**.
- **Node**: 40 bytes, `{vptr, kids, count, props, parent=0, 5 more zero words}`, `vptr` always
  `CautionConfig.so + CC_NODE_VPTR` (one shared vtable pointer for every node, rows and options
  alike — `mm_install.py`'s `node()` helper).

### Dynamic ProcId allocation

`mm_install.py` hand-picks three fixed ProcIds (`0xF0`/`0xF1`/`0xF2`) because it only ever installs
three known mods. A generic loader instead allocates one ProcId per **discovered** property (not
per mod file — a mod can declare several rows), starting at `0xF0`. **Confirmed (2026-12-02): this
isn't actually scarce.** A full scan of every ProcId (`0xE` field) across all 2,786 stock property
lists in `CautionConfig.so` found the highest value Sony uses anywhere is `0xE8` — nothing above it
is used at all, so `0xE9` upward is free. The real cap on concurrently-installed mods is the
`libObj.so` `.bss`-tail node-pool budget and the label-resid pool (see below), not ProcId scarcity.

### Label text — the real open constraint

A row's label (`property id 0`) is a **string resource id** into `string_english.uxc`, not a raw
pointer — Sony's label widget resolves it through the resource table. `mm_install.py` sidesteps
this by repurposing five already-unreferenced resids it found by inspection (`MM_LABEL_PF`,
`MM_LABEL_LOOK`, etc.) and overwriting their text in a private copy of the uxc file. For a generic
loader, a mod's display name isn't known until its `.mod` file is scanned, so this can't be
pre-baked the way `mm_install.py`'s five strings are.

Three options were tried, 2026-12-02 (continuing from the `0xE9`-ProcId/`0xE8`-ProcId-ceiling work
above, same session):

1. **Pool of unreferenced resids, in-place text overwrite.** Extend the search that found the
   existing five (described in `mm_install.py`'s own header comment) to find enough spare
   unreferenced strings to cover `MAX_MODS`, and overwrite whichever pool slot a newly-discovered
   mod claims with new text, same length budget as the original string. **Confirmed working — this
   is what `mm_install.py` already does for Android Apps/PerfFix/Look/LogC3/Classic Chrome/
   PhotonBin 6MP.** Limitation: new text must fit inside the original string's byte length
   (null-padded, never grown).
2. **Raw string pointer at property type 0.** **Tested live: does not work.** A throwaway row
   (ProcId `0xE9`, otherwise byte-for-byte identical to the already-working PerfFix row — same
   vptr, same stock On/Off option objects, only property id 0's value changed) was added to Setup
   page 6 with `{0x0, 0, (int)"Arbitrary Text!"}` instead of a resid, where the string is a real,
   stable literal in the cave's own `.rodata`. Confirmed live via direct memory read: the row
   genuinely exists and is correctly linked (`page_cnt` includes it, its own node's `kids`/`props`/
   ProcId are all exactly as built, the label field holds the real pointer address into the cave).
   But it **does not appear in the rendered list at all** — navigating down from the last real row
   goes straight to the tab bar, and navigating back up from the tab bar lands straight back on the
   last real row; there is no blank or garbled row in between. The framework silently excludes a
   row from the navigable list when its label fails to resolve, rather than crashing or showing
   garbage — a graceful degradation, but it rules this option out entirely.
3. **Live table-slot redirection within `string_english.uxc` itself.** `string_english.uxc`'s own
   offset table turns out to be a **direct-indexed array, not searched or hashed** — confirmed
   empirically across every one of its 5,958 entries, zero exceptions: `table[i]` (a `u16` at file
   offset `0x10 + i*2`; `0xffff` = unused) holds `(byte_offset_from_data_base >> 2)` of a record
   `[u32 id = 0x1e000000 | (0x4e000 + i)][utf-8 text]\0`, i.e. `index = (resid & 0xffffff) - 0x4e000`
   exactly, with no exceptions across the whole table. The real file content (`219,996` bytes) ends
   well short of the next 4 KiB page boundary, and that trailing page-padding reads as genuine
   zero-fill live (confirmed) — free space for new records, no file growth needed. No CRC or
   signature protects this container (confirmed in prior research, [E0515](../evidence/0515-complete-menu-tree-modes-and-modification-contracts.md)).
   - **Redirecting an already-boot-time-valid slot (i.e. one of the pool resids from option 1) to a
     brand-new record in that free space is confirmed working, live, no reboot**: repointing
     `0x0204f290`'s table slot at a freshly-written `"TableTest"` record made the on-screen PerfFix
     row's label change to "TableTest" immediately, on the very next redraw. **This removes option
     1's length limit entirely** — a pool resid's new text can be any length that fits in the free
     space, not just the original string's byte count.
   - **Claiming one of the table's 1,598 slots that read `0xffff` at boot (i.e. a resid nothing in
     the static menu tree ever referenced) does not work**, even after populating it live with a
     correct offset and a correctly-formatted record (verified byte-for-byte identical in shape to
     the working redirect above — same record format, same free-space region, only the specific
     resid/slot differs). The row is linked exactly like the option-2 test (confirmed via direct
     memory read) but is excluded from the rendered list the same way. The one variable that
     differs between the working and non-working case is whether that specific resid's table slot
     held a real (non-`0xffff`) value **at process boot** — strongly suggesting a validity
     cache/index built once when the `.uxc` resource is first opened (separate from this offset
     table, gating on "was this ID ever touched during the original static construction", not on
     the table's live content). Reaching a genuinely new resid would need the file patched *on
     disk* before process start — `/usr` is mounted read-only on this firmware (confirmed:
     `/dev/dnflasha15 on /usr type ext2 (ro,relatime,errors=continue)`), so that needs a
     `mount -o remount,rw` first, then a reboot for the fresh process to parse the modified file.
     Not attempted this round (a materially bigger, less-reversible step than anything else in this
     document, and it overlaps with "Next phase: cold-boot bootstrapping" below more than with
     live/RAM-only installs) — flagged as the concrete next step if a mod ever needs more unique
     labels than the unreferenced-resid pool has room for.

**Recommend (1) upgraded by (3)**: keep using the unreferenced-resid pool for labels (still the only
way to get a *new* row talking through the existing static menu tree without a reboot), but assign
each pool slot's text via table redirection into free space instead of in-place overwrite — same
resids, same `TEXTS`-style region mechanism, just no more length ceiling. Option (2) is dead. The
"genuinely arbitrary, unlimited-count labels" version of option (3) is real but gated on the
on-disk-plus-reboot step, i.e. it's a cold-boot-phase concern, not something further RAM-only
experimentation will unlock.

**Candidate resolver functions found (2026-12-01, unverified):** `viewUnified2.so` exports
`ux::wgtlay::LayoutConverter::getUnicodeString(unsigned short, const char*&)`,
`::getAsciiString(unsigned short, const char*&)`, and `::getResID(unsigned short, unsigned int&)`
-- the right shape for "resid in, string pointer out," and a plausible target for hooking (per
the alternative design: patch this resolver to answer synthetic reserved resids with our own
dynamic string, instead of maintaining a finite spare-resid pool). **Not yet confirmed**: live
reads at the computed vtable-slot addresses returned values that don't look like valid code/data
pointers, so either the live-address translation for this specific symbol has an error, or these
symbols are not vtable slots the way the earlier `CmnViewSettingNode`/`CmnViewSettingProperties`
constructors were (possibly raw function bodies Ghidra's auto-analysis didn't identify as
functions). This needs a fresh verification pass before being relied on -- treat it as a lead, not
a confirmed mechanism.

### Proposed mod config/property ABI (`define_config`/`get_property`/`set_property`)

User-proposed lifecycle (2026-12-02), evaluated against everything confirmed above: a `.mod`
exports an optional `define_config()` returning a schema object the loader renders rows from,
plus `get_property()`/`set_property()` so the loader can restore SD-persisted values at load and
let the mod validate/clamp them. Order: `on()` → `define_config()` → loader reads the prop list →
loads saved values from SD → calls `set_property()` on each → calls `get_property()` back (the
*validated* value, since the mod may clamp/reject) → renders the page from those.

This is sound and fits everything confirmed in this document:
- It's the natural generalization of "Dynamic ProcId allocation" and "Page integration" below —
  `mods_menu.c` hand-codes each row's `mm_prop` list in C today; `define_config()` turns that into
  data the loader builds generically, and every kind confirmed buildable above (on/off,
  multi-option, submenu) maps directly onto a schema entry, submenus included (confirmed: a
  submenu is just a row whose child is another page object, no special-case node type needed).
- The `set_property()` → `get_property()` readback is the same idiom already used everywhere else
  in this codebase: `mm_install.py`'s install script never trusts a write without reading it back,
  and `look_set()` doesn't trust a requested value either — it clamps against hardware state and
  the row displays whatever actually stuck. This formalizes that same pattern for SD-persisted
  settings instead of live hardware state.
- Rendering strictly *after* the config/restore round trip matches this session's core lesson:
  patch the page once, after everything else has settled — never tie the page patch to anything
  that could re-fire.

Sketch of the schema shape (not yet built or verified against the emulator):

```c
enum mm_prop_kind {
    MM_KIND_ON_OFF,      /* reuses Sony's own stock On/Off CmnViewSettingProperties -- 0xC=0 */
    MM_KIND_OPTIONS,     /* N-way radio list -- 0xC=0 row + 0xC=2 option children */
    MM_KIND_SUBMENU,     /* row -> sub-page of further mm_prop_desc entries -- 0xC=3, no ProcId */
    MM_KIND_REUSE_NATIVE /* escape hatch: point this row at an EXISTING stock ProcId's own 0xC=4
                          * handler (e.g. EditDeviceName's text keyboard) -- see "no generic
                          * text/numeric input row exists" below; the mod gets that ProcId's
                          * get/set calls, not a new native widget */
};

struct mm_opt_desc { const char *label; int32_t value; };

struct mm_prop_desc {
    enum mm_prop_kind kind;
    const char *label;              /* resolution mechanism still unresolved -- see "Label text" above */
    const char *hint;                /* optional, property id 0x6 */
    union {
        struct { const struct mm_opt_desc *opts; int n; } options;   /* MM_KIND_OPTIONS */
        struct { const struct mm_prop_desc *children; int n; } page; /* MM_KIND_SUBMENU */
        uint32_t reuse_procid;                                       /* MM_KIND_REUSE_NATIVE */
    };
};

struct mm_config { const struct mm_prop_desc *props; int n; };

/* Mod-exported entry points (all optional except on()/off(), per the existing SMOD v2 ABI). */
struct mm_config define_config(void);
int32_t get_property(uint32_t prop_index);
void    set_property(uint32_t prop_index, int32_t value);
```

Concrete friction this surfaces (none are blockers, all are decisions the loader needs to make):

1. **ProcId allocation is per declared *property*, not per *mod file*.** A mod whose
   `define_config()` declares 3 rows burns 3 ProcIds. Not a scarcity problem any more (confirmed:
   nothing above `0xE8` is used anywhere in `CautionConfig.so`), but the loader still needs to sum
   across every mod's declared properties when assigning them, not count mod files.
2. **Label text is still the open constraint above, not fully solved by this proposal** —
   `define_config()` hands back a label string, and the resid-pool approach is the only RAM-only
   mechanism (raw pointer is confirmed dead; live table-expansion into a genuinely new resid is
   confirmed dead too, without a reboot — see "Label text" above). Table redirection does remove
   the length ceiling on pool entries, so the real open question is sizing the pool (how many spare
   resids exist), not length budget or mechanism choice.
3. **No generic text/numeric input row exists** (confirmed: `0xC=4` is always a dedicated native
   handler). `MM_KIND_REUSE_NATIVE` above is the honest shape of that limitation: a mod wanting
   free-text or numeric entry points its row at an *existing* stock ProcId and gets that ProcId's
   own get/set calls, not a new synthesized widget.
4. **No-SD fallback.** This emulator has shown `NO CARD` on screen this session; `get_property()`
   needs a defined answer (presumably a mod-chosen default) when there's nowhere to restore from.
5. **Timing of `define_config()` vs. runtime-state readiness.** `look_ready()` today depends on
   state the *installer* sets up (`LK->magic==LK_MAGIC`), not the mod itself — a generic loader
   needs a defined order between "runtime state blocks exist" and "mod's `on()`/`define_config()`
   runs," or a config query too early could report wrong bounds.

### Page integration (kids-array growth)

Now prototyped twice, not just once: Setup page 6 (3 rows appended) and, as of this session, all 11
Applications-tab page instances (4-entry `kids[]` built fresh per container — see "Applications
tab: final architecture" below). The generalization below (append N instead of a hand-counted
number, across however many target pages a mod declares) is still the open step.

Exactly `mm_install.py`'s existing mechanism, generalized from "append 3" to "append N":
build a new kids-pointer array in free RAM (`libObj.so`'s `.bss` tail is where `mm_install.py`
already puts its node pool — `NODES_OFF = 0x10e2c80`) containing the page's original entries plus
one pointer per currently-enabled-and-fitting mod row, then atomically repoint the page node's
`kids` (+4) and `count` (+8) fields. Rescanning (on every menu-open, mirroring the a6400 core's
live-rescan behavior) means: recompute the desired row set from what's on the SD card now, rebuild
the array in a **fresh** region (never reuse the live one while it might still be referenced,
same "old core stays mapped" principle `MOD_LOADER_V2_DESIGN.md` uses for core upgrades), then do
the two-word repoint.

### Install safety

`mm_install.py`'s generated shell script already does region-based precheck/write/readback/
rollback (`gen()`'s `install`/`revert` modes) without a ptrace thread-freeze — it relies on reading
back immediately after each write and only ever touching regions nothing else is racing to read
(freshly-chosen free RAM, or a two-word pointer swap). A generic core should keep this pattern
(it's simpler and a6000 already has a full root shell, unlike a6400's reason for using `mlv2_guard`
+ ptrace in the first place) but **should** adopt the a6400 guard's thread-freeze for the page's
`kids`/`count` repoint specifically, since that's a live pointer the running UI thread might be
mid-read of — the lowest-risk two words to freeze around, not the whole install.

## Scope for a first cut

- **Plain On/Off toggle mods only** (`SMOD_V2_FLAG_ACTION` and `SMOD_V2_FLAG_SUBMENU` mods need
  per-mod synthesized option property lists, not just a reused stock On/Off child — defer).
- **No dedicated tab, no new menu page** — rows land on the existing Setup page 6, exactly where
  `mm_install.py`'s rows already prove the mechanism works on real hardware.
- **Supersedes, not coexists with, `mm_install.py`**: once this lands, Look/PerfFix/PhotonBin
  become ordinary SMOD v2 `.mod` files loaded through it (this is `mods/a6000`'s existing Phase 4
  item), and `mm_install.py` becomes the reference implementation this generalizes from, not a
  thing the generic loader needs to interoperate with at runtime.

## Applications tab RE notes (2026-12-01, Ghidra-assisted)

Per-user direction, the install surface for this design is the **Applications tab's top-level
list** (the page showing "Application List" / "Introduction" rows), not a dedicated new tab --
live screenshots confirmed the tab bar has at most half a tab-width of spare room on each side,
not enough for a full new icon, and the user wants Mods filed under the Applications tab itself
rather than one level deeper inside the icon-tile "Application List" sub-screen.

Ghidra (12.2, headless, no native decompiler available for `linux_arm_64` -- disassembly/xref
only) against `CautionConfig.so` and `viewUnified2.so` from this session's firmware capture
established:

- Sony's menu is **not** a static data table. It is hundreds of individually hand-written C++
  subclasses of `CmnViewSettingNode` (one per setting -- `CmnViewSettingNodeCreativeStyle`,
  `CmnViewSettingNodeWhiteBalance`, `CmnViewSettingNodeStillImageSize`, etc.), each constructed by
  a static initializer (`_INIT_3`, `_INIT_4`, ... in `CautionConfig.so`) at library load time.
  This is why `mm_install.py`'s `DEFAULT_PAGE` constant has **zero code cross-references** --
  nothing ever re-reads that address by a literal operand; it's simply where the constructor left
  the finished object in `.bss`.
- Real, demangled constructor signatures (confirms the node/props layout exactly):
  - `CmnViewSettingNode::CmnViewSettingNode(CmnViewSettingNode **kids, int count, const CmnViewSettingProperties *props)`
  - `CmnViewSettingProperties::CmnViewSettingProperties(const _settingProperty *list, int n)` --
    this object is only 8 bytes (`{list_ptr, count}`); mm_install.py's own `struct mm_props` is a
    deliberate mirror of this real Sony type, and Sony's raw list entries are the real
    `_settingProperty` type mm_install.py calls `mm_prop`.
- A real named object, `cmnViewSettingNodeRootApplicationList` (plus its properties,
  `cmnViewSettingPropertiesApplicationListRoot`), exists in `CautionConfig.so` and is provably
  correct: its `props` field, read live from the emulator, matched the independently-computed
  properties address exactly. Ghidra's default image base for this import was `0x10000` --
  subtract that from any Ghidra-reported address before adding the live `CautionConfig.so` base.
  - Node: `CautionConfig_base + 0x1c92e4`
  - Properties: `CautionConfig_base + 0x1c34c4`
- **This object is not the live UI render node.** Read live (including while the Applications tab
  was actually on screen), its `kids`/`count` are always zero, and its `parent` points to a
  206-child global object -- consistent with a flat **registry/management entry** (used for
  lookup or reset-to-default), not the rendered page. The actual on-screen page, by the same
  pattern Setup page 6 uses, most likely lives in `viewUnified2.so` instead, referencing this
  `CautionConfig.so` object rather than being it. That cross-library reference is the next
  concrete, scoped lookup -- not another open-ended search.

**Update (same session): that object is the wrong target.** A direct raw-byte search of
`viewUnified2.so` for `cmnViewSettingNodeRootApplicationList`'s live address found zero
references. Separately, this emulator's synthetic NAND has **no installed PlayMemories apps at
all** (`/setting` has no `.spk` packages, only `appfw_infra`) -- which is consistent with that
object's permanently-empty `kids`/`count`: it is almost certainly the **dynamic registry of
installed third-party apps** (what you'd see as icon tiles one level deeper, inside "Application
List"), not the static "Application List" / "Introduction" top-level page itself. Those are two
different objects. The real page, like Setup page 6, likely has **no friendly symbol name at
all** (found only by raw offset in `viewUnified2.so`'s `.data`, the same way `DEFAULT_PAGE` was) --
a plain symbol-name search won't find it; it needs the same kind of RE Setup page 6's own address
originally took, which is out of scope for a quick follow-up and is left as the next real task if
this location is pursued further.

## Applications tab RE notes, continued (2026-12-02, Unicorn + live-memory + GDB) — superseded

Picking up from "that object is the wrong target" above: the real top-level Applications page
(the one rendering "Application List" / "Introduction") was located and its two visible rows
positively identified, but the page **container** at first looked unstable the way Setup page 6's
isn't — a live bulk scan for `CmnViewSettingNode`'s shared vtable found ten simultaneous matches
with this exact shape, and re-scanning later found those same ten addresses holding unrelated
content. A GDB hardware watchpoint never fired despite the content provably changing (this QEMU
board model likely doesn't implement the ARM debug registers GDB's stub assumes), and no code
cross-reference to the container could be found by any static means available (Ghidra's analyzer
can't resolve the register-indirect addressing these constructors use into a data xref without a
native decompiler, which this Ghidra install doesn't have for this architecture). This led to a
recommendation, **since abandoned**, to hook `CmnViewProcessDataMgr`'s already-working vtable and
re-apply the row splice on every observed access instead of patching once at install time.

**That recommendation turned out to be both unnecessary and actively harmful.** The "ten unstable
addresses" were real, but they were ten of the **eleven separate, statically-built instances**
found the next session (see "Applications tab: final architecture" below) — not one container
being rewritten over time, but eleven distinct ones, each legitimately holding different content
depending on which UI context currently references it. A one-time install-time patch of all eleven
is correct and sufficient; no hook is needed. The since-implemented hook-based design (re-scanning
a ~550 KB pool on every `CmnViewProcessDataMgr` call) was built, tested, and found to actively
break the page (rows rendered with no labels and zero of them selectable) — almost certainly the
scan's own cost, run on every redraw, corrupting timing-sensitive state. **Lesson: when a structure
turns out to be built once and never moves, patch it once — don't reach for a hook "to be safe"
before confirming the structure actually needs re-patching on every access.** The investigation
narrative above (GDB watchpoints not firing, no static xrefs found, etc.) remains accurate as a
record of what was tried and why each avenue stalled; the fix came from a different kind of
analysis entirely (emulating the constructor in isolation — see below), not from pushing harder on
any of those stalled avenues.

## Applications tab: final architecture (resolved, 2026-12-02)

This is what `mods/a6000/mods_menu/mm_install.py`/`mods_menu.c` actually build today.

### The page is built 11 times, not once

`viewUnified2.so`'s own static initializer (Ghidra: `_INIT_70`) constructs the "Application List /
Introduction" page **eleven separate times**, each at its own fixed, file-intrinsic `.bss` offset —
not a single shared instance, and not dynamically allocated. This is the real explanation for the
"ten unstable addresses" above: different UI contexts (normal shooting, movie, playback, ...) each
keep their own pre-built copy of this page, and which one is "live" depends on which context you
navigated in from. A single hardcoded address only ever worked by luck, on whichever boot/context
happened to pick that slot.

Found by loading `viewUnified2.so` into a Unicorn Engine harness, executing `_INIT_70` in
isolation, and logging every call through the `CmnViewSettingNode` constructor's real PLT thunk
(found via its GOT slot, not its symbol name — the symbol only resolves to a useless Ghidra
"EXTERNAL" placeholder with zero xrefs, the same kind of dead end the investigation above hit
repeatedly; the GOT-slot approach is what got past it). Of ~400 constructor calls, 43 build a
`count==2` node (found by walking backward from each call site for a `movs r2,#2`); 11 of those 43
have a `kids` pointer matching one of 11 known GOT-pair addresses in `viewUnified2.so`'s own
`.data` (`R_ARM_GLOB_DAT`-relocated to `&cmnViewSettingNodeRootApplicationList` /
`&cmnViewSettingNodeRootIntroduction`). The 11 `(container_offset, got_pair_offset)` pairs are
`mm_install.py`'s `APP_PAGE_PAIRS` constant — both offsets are relative to `viewUnified2.so`'s own
load base, so they hold across boots even though the base itself doesn't (confirmed: this
firmware's library load bases are **not** fixed-address across boots, contrary to an
earlier-session assumption).

### Install-time patch, not a runtime hook

Each of the 11 containers gets patched **once, at install time**, directly — the exact same
one-shot `page_kids`/`page_cnt` region-write pattern `mm_install.py` already used for Setup page 6,
just applied 11 times instead of once:
- read the container's live `kids`/`count` (precheck: must be `count==2`, `kids==` its known
  GOT-pair address — same stock-vs-installed-vs-foreign semantics as every other region);
- read the GOT-pair's own 8 bytes live (this is **never** modified by the patch — only the
  container's own `kids` field is redirected elsewhere — so it's always safe to read regardless of
  current install state, in both install and revert);
- build a new kids array in the same `libObj.so` `.bss`-tail node pool Setup page 6's rows already
  live in, and repoint the container's `kids` (+4) and `count` (+8) fields.

### One GOT-pair validates differently — don't assume an address-range sanity check is safe

Of the 11 GOT-pairs, 10 resolve to `applist`/`intro` addresses inside `CautionConfig.so`'s own
mapped range, as expected. The 11th (container offset `0x4c4558`, GOT-pair offset `0x4a4620`)
resolves to addresses *outside* that range entirely — but dereferencing one level further (`+12`,
the node's own `props` field) shows it correctly matches
`cmnViewSettingPropertiesApplicationListRoot`/`...IntroductionRoot` exactly, same as the other 10.
**This one is legitimate; it's just not in the range initially assumed.** Worse: this was also,
empirically, **the one actually live and displayed** on the boot where this was found, so an
address-range sanity check that skips it silently breaks the whole feature on that boot while
still reporting success on the other 10. `probe_apps()` validates by dereferencing and comparing
the `props` field against `APP_LIST_PROPS_OFF`/`APP_INTRO_PROPS_OFF`
(`cmnViewSettingPropertiesApplicationListRoot`/`...IntroductionRoot`, CautionConfig.so-relative),
never by address range.

### What's actually on the Applications tab now

Per-user direction, the final row layout replaces the stock two-row list entirely:

| Row | Source |
|---|---|
| **Android Apps** | stock "Application List" row, relabelled — its own resid (`0x204f34a`) patched directly in `string_english.uxc` (confirmed used by no other property list in `CautionConfig.so`, so this doesn't affect any other on-screen text) |
| **PerfFix** | the exact same row node already on Setup page 6 |
| **Look** | ditto |
| **PhotonBin 6MP** | ditto |

"Introduction" is dropped (not shown, not referenced by the new `kids[]` — the underlying stock
object is untouched, just no longer pointed to from this page). Each of the 11 containers' `kids[]`
is `[applist_node, rA, rB, rC]`, `count=4` (`rA`/`rB`/`rC` being Setup page 6's already-proven
PerfFix/Look/PhotonBin row nodes). **A row object can be a child of two different parent pages at
once** — confirmed live: changing a value from either parent is reflected in the other, no
corruption, no crash, clean back-navigation from both.

This was reached after an intermediate design (a single "Mods" submenu row, `0xC=3`, whose own
`kids[]` were `rA`/`rB`/`rC`) that also worked mechanically but rendered unexpectedly: because
`rA`/`rB`/`rC` each have their own children (their On/Off or 5-option children), nesting them under
a `0xC=3` row displayed them as three **swipeable tabbed pages** ("1 2 3" at the top), not as a
vertical list of three selectable rows. Placed as **direct children of a top-level tab page**
(Applications tab or Setup page 6) instead, the exact same objects render correctly as a plain
vertical list with value previews, each opening its own correct native popup on selection. The
distinguishing factor is the **parent's own type** (top-level tab page vs. a `0xC=3` submenu row),
not anything about the child nodes themselves — see "Row and submenu type catalog" below for the
confirmed mechanics of real submenus.

### Operational notes for testing against this emulator

- **`-icount shift=0,sleep=on` must stay on.** Removing it (tried once, to rule out icount-related
  install slowness as the cause of an apparent freeze) made the camera's own idle/watchdog timers
  run unthrottled against real time, triggering an even faster auto-poweroff (cold, not warm) than
  normal — the guest's internal timing assumes this pacing; don't disable it to chase a performance
  symptom.
- **The camera's own idle power-save can fire mid-install** if the install script runs long enough
  in real elapsed time (more regions now — 11 extra `app*_kids`/`app*_cnt` pairs roughly doubled
  total region count from Setup-page-6-only installs). This isn't a bug introduced by the patch;
  it's the same idle timer that was already there. Wake it back up via `camui.py`'s `/vm`
  `{"op":"system_reset"}` (it detects `suspended` status and substitutes `system_wakeup` + `cont`
  automatically) — but if the shell-socket chardev itself stops accepting new TCP connections
  afterward (seen more than once: QMP reports `running`, but every new connection attempt times out
  or gets "no shell on the socket"), a full process restart (kill both the `camui.py` and
  `qemu-system-arm` processes, relaunch via `camui.py --launch`) is more reliable than continuing to
  fight the wake path.
- **Always launch through `camui.py --launch`, not a raw `qemu-system-arm` command line copied from
  `ps`.** `camui.py` manages its own QMP socket path and serves the web preview
  (`http://localhost:8642`); relaunching the inner `qemu-system-arm` process directly (even with an
  otherwise-identical command line) leaves `camui.py`'s existing instance pointed at a dead QMP
  socket, with no visible symptom beyond the preview going blank.
- **Batch multiple small `/proc/pid/mem` reads into one shell round trip when there are more than a
  couple of them.** Each `a6kshell.py` call is a fresh TCP connect, and the shell-socket chardev
  wedges (`"no shell on the socket"`, requiring a full restart) after enough rapid connects. That
  said, a *single* combined read of all 11 pages occasionally ran far slower than expected for
  reasons that didn't reproduce consistently enough to root-cause (plausibly an occasional slow
  `/proc/pid/mem` access under this specific icount-throttled configuration) — `probe_apps()`
  currently reads one page at a time (slower, but each read is small and individually fast) with a
  generous per-call timeout (180s) rather than one large combined read, as the more robust
  tradeoff. If install-time connection count becomes a problem again, revisit batching with that
  slowness risk in mind.
- **Consolidate `push_blobs()`'s file transfers.** Before this session, >40 regions meant >80
  individual file pushes (one per region's original + new bytes), each its own TCP connect — likely
  itself enough to wedge the shell-socket chardev on a large install. `push_blobs()` now pushes
  exactly two files (`o_all.bin`/`n_all.bin`, all regions' bytes concatenated, 4-byte aligned per
  region) regardless of region count; the generated install/revert script extracts each named
  per-region file locally (`dd`, no network cost) from those two blobs before running its existing,
  unchanged precheck/write/rollback logic.
- **A revert built against a different version of the install than what's currently live won't
  recognize the live state.** Changing what a region's "installed" value looks like (e.g. this
  session's `app*_cnt` going from 3 to 4 when the design changed from one submenu row to four flat
  rows) means a revert run against memory still holding the *previous* version's installed value
  sees neither the current "stock" nor the current "installed" hash, and leaves that region alone
  rather than guessing — correctly cautious, but it means a live camera with an old install must be
  fully rebooted (not just reverted) before installing a version that changed region shapes.

## Row and submenu type catalog (confirmed from stock data, 2026-12-02)

Pulled from the real property schema across all ~2,786 `cmnViewSettingPropertyList*` objects in
`CautionConfig.so` (not guesswork) — directly relevant to what new row/mod *kinds* are buildable
with pure data (no new native code) versus what needs reusing or hooking an existing native
handler.

### Confirmed field IDs

| id | meaning |
|---|---|
| `0x0` | label resid |
| `0x1`, `0x2`, `0x4` | extra column resids (multi-column option lists, e.g. image-size entries show size/aspect/quality side by side) |
| `0x6` | hint/description resid (under the label; present on almost every row and option) |
| `0xB` | 0 = no value preview on the row, 2 = row shows its current value |
| `0xC` | popup/behavior type — see table below |
| `0xE` | ProcId (dispatches through `CmnViewProcessDataMgr`, same mechanism the existing rows use) |
| `0xF` / `0x10` | option leaf: value-to-set / value-that-marks-this-option-selected |
| `0x12` | seen only on Playback-action rows (Delete/Protect/etc.), value 0 in the one sample seen — likely an action-subtype flag, not otherwise characterized |
| `0x14` | seen on multi-column option leaves, looks like a sort/icon index, not otherwise characterized |

### The `0xC` enum

| `0xC` | stock count | meaning | buildable with pure data? |
|---|---|---|---|
| `0` | 140 | row → inline option popup (PerfFix/PhotonBin's On/Off style) | yes — existing mechanism |
| `1` | 847 | option leaf, simple variant (multi-column lists, e.g. image size) | yes |
| `2` | 1455 | option leaf, radio-style (`0xF`/`0x10` present) — what Look's 5 options use | yes |
| `3` | 5 | row → **submenu/sub-page** (no ProcId — pure navigation) | yes — confirmed live, see below |
| `4` | 91 | row → dedicated full-screen native handler (text editor, date/time picker, area/map picker, a whole settings-group page, ...) | no — the actual widget is native C++ code keyed off that specific ProcId |
| `5` | 5 | Playback-specific action dialogs (Delete/Protect/etc.) | no |
| `7` | 17 | option leaf that also triggers a jump/launch (e.g. "Download Application" inside custom-button assignment) | no — hybrid native behavior |

`0xC=4` covers a wide range of genuinely different widgets (confirmed via stock examples:
`EditDeviceName` — a free-text keyboard; `ClockDateTimeSetup`/`ClockAreaSetting` — date/number
wheel pickers; `CinematoneRoot`/`SetupGPSSettingsRoot` — whole settings-group sub-pages) — the
property schema doesn't distinguish between them; the widget shown is purely a function of that
row's own ProcId-specific native code. **There is no generic, data-only text or numeric input row
in this framework.** To get real text/number entry for a future mod, the practical options are (a)
reuse an existing `0xC=4` ProcId's native handler by giving a new row that same ProcId (same
"repurpose an existing mechanism" pattern already used for relabelling unreferenced strings), or
(b) fake numeric entry via the option-popup mechanism (list each value `0, 1, 2, 3, ...` as its own
option leaf) — clunkier, zero new RE needed.

### Submenus are confirmed to nest via the exact same node type, recursively

`CustomFunctionRoot` (`0xC=3`, no `0xE`) was read live: its own node has `kids`/`count=2`;
dereferencing child 0 shows it is itself a full `CmnViewSettingNode` with its own `kids`/`count=6`/
`props` — i.e. **a submenu row is just a row whose child is another page object**, exactly the
same `CmnViewSettingNode{kids,count,props}` type already used for every page/row in this document.
No new node type or mechanism is needed to build a real "list of rows" submenu — only the earlier
mistake (nesting rows that *already have their own children* directly under a `0xC=3` row, causing
them to render as tabs instead of a list) needs to be avoided: a submenu's own children should be
either plain leaf rows (no further children) if a flat list is wanted, or the tab-paging behavior
should be deliberately chosen when it's the better fit (e.g. grouping several related full-option
rows under one named entry point).

## Status: resolved vs. still open

**Resolved this session (2026-12-02):**
- The Applications-tab page-container stability question — the 11-fixed-offset discovery and
  one-time install-time patch fully replace the earlier hook-based recommendation (see
  "Applications tab RE notes, continued" above, now marked superseded). PerfFix/Look/PhotonBin are
  live on the Applications tab today, as flat rows alongside "Android Apps" (relabelled from
  "Application List"; "Introduction" dropped).
- **The `0xF0..0xFF` ProcId budget was never a real limit** — it was a conservative placeholder
  from only confirming those 3 specific values were unused, not an actual constraint. A full scan
  of every `0xE` (ProcId) field across all 2,786 stock property lists in `CautionConfig.so` found
  the highest ProcId Sony uses anywhere is `0xE8` — nothing above it is used at all. The real free
  range is `0xE9` upward, effectively unbounded by stock collisions; `MAX_MODS` doesn't need to be
  16, and ProcId scarcity isn't the real limiting factor (the `libObj.so` `.bss`-tail node-pool
  budget is).
- **The raw-string-pointer label option is confirmed not viable** (see "Label text" above): tested
  live with a throwaway row — the row is correctly built and linked in memory, but is silently
  excluded from the rendered/navigable list.
- **`string_english.uxc`'s offset table is direct-indexed (`index = (resid & 0xffffff) - 0x4e000`,
  zero exceptions across all 5,958 entries) and the redirection is live/honored** — repointing an
  already-pool resid's table slot at brand-new free-space text changed its on-screen label
  immediately, no reboot, no length ceiling. **But claiming one of the table's 1,598 boot-time-
  `0xffff` slots for a genuinely new resid does not work**, even with a byte-identical, correctly
  formatted new record — some validity cache/index built once at boot (separate from this table)
  appears to gate on whether a resid was ever touched during the original static construction. A
  real fix needs the file patched on disk before process start (`/usr` is read-only, confirmed,
  so that also needs a remount) — not attempted; a cold-boot-phase concern, not a further
  RAM-only experiment.

**Still open, for generalizing beyond these 4 specific rows:**
1. Size the unreferenced-resid pool: how many spare resids actually exist beyond the 6 already
   found by inspection, to set a real `MAX_MODS` bound (now gated by resid-pool size and node-pool
   space, not ProcId scarcity, and no longer gated by per-label length thanks to table redirection).
2. Confirm the `0xE9`-and-up ProcId range holds on every Setup page 6 build this targets, or only
   the specific 3.21 build scanned so far (addresses in this doc's reference come from this
   session's `reference_layout_ilce6000.txt` capture, same firmware).
3. Decide the on-disk layout for the node pool and kids-array scratch space inside `libObj.so`'s
   `.bss` tail once it must size for up to `MAX_MODS` rows across multiple pages instead of a small
   fixed set — `mm_install.py`'s current `NODES_OFF`/`PK_OFF` math (the `regions()`
   `n_nodes`/`kA`/`kB`/`kC`/`pk` computation, now also the Applications-tab `app_entries` loop) is
   the worked example to generalize into something sized at install time from however many `.mod`
   files are actually found, rather than hand-counted per named mod.

## Next phase: cold-boot bootstrapping

Everything above is installed by `mm_install.py` being run manually, over the shell, against an
already-booted camera — RAM-only, lost on power-off, same as it always has been. The next phase is
making this install happen automatically at cold boot, without a host pushing anything over a
shell each time. Not yet started; relevant existing groundwork:

- `mods/a6000/mod_runner/runner.c` — a standalone, no-menu-integration SMOD v2 loader (parses the
  header, `mmap`s RWX, copies code, verifies the FNV-1a hash, flushes the icache, calls `on()`/
  `off()`) proving the *loading* mechanics work on this body, independent of this document's
  menu-row mechanism. Doesn't yet combine the two.
- The a6400-family Mod Loader v2 architecture (`tools/native_camera/mlv2/`: `shim.c` + `core.c` +
  `mlv2_guard.c`) already solves "install safely without a running host," via a permanent shim in a
  code cave plus a `ptrace`-based guard — built for a different body/UI model (tab-based, not
  page-row injection), but the shim/guard install mechanics themselves are largely body-agnostic
  (see `tools/native_camera/mlv2/mlv2.h`'s `MLV2_TARGET_*` blocks for the per-body parameterization
  pattern).
- Open question not yet investigated: where in the a6000's own boot sequence a cold-boot hook could
  run the equivalent of today's `mm_install.py install` before (or as) the menu first renders, and
  whether that needs a persistent on-NAND component (unlike everything in this document, which is
  RAM-only and vanishes on power-off) or can still be triggered from a late-boot RAM-only stage.
- A genuinely-cold-boot install gets the "Label text" section's unreferenced-resid-pool limit for
  free: patching `string_english.uxc` **on disk** before `im.elf` first starts (this phase needs a
  `/usr` read-write remount anyway, or a repack at provisioning time) means the normal static
  construction pass parses whatever new table entries are there from the start — no boot-time
  validity cache to fight, unlike the live-patch case above. Worth re-testing the claimed-`0xffff`-
  slot approach once this phase exists, since it may turn out to need no resid pool at all.
