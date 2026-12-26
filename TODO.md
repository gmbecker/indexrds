# TODO

## Error Handling
- [ ] Extend `rdsi_return_t` in `src/indexrds.h` with specific `rdsipath` parse/evaluation error codes (e.g. `RDSI_PATH_BAD_AXIS`, `RDSI_PATH_BAD_NAME`, `RDSI_PATH_BAD_PRED`, `RDSI_PATH_BAD_OP`, `RDSI_PATH_SYNTAX_ERR` in the `-10..-19` range) and update `src/rdsipath.c` to return them instead of generic `-1`.
- [ ] Consider recording parse error offset/message on `rdsipath_stream_t` and adding an `rdsi_strerror(rdsi_return_t)` helper for C/R error reporting.

## Parser (`src/rdsipath.c`)
- [ ] **[High Priority]** Support both top-level path union (`/a/b/df | /a/c/df`) and step-level name alternation (`/a/(b|c)/df`) in `RDSIPath`:
  - **Lean flat-table option (~130 net new lines)**: split top-level `|` (outside quotes, `(...)`, `[...]`) in `apply_rdsipath` and deduplicate merged matchsets with `seen[]`; add a flat `name_table` on `rdsipath_stream_t` (`first_name_offset` + `n_names` on `rdsipath_step_t`) to handle `(b|c)` name alternation inside `parse_path_step` and `step_through_elt`.
  - **Possible larger rewrite (~300–450 lines)**: replace the flat `step_table`/`pred_table` representation with a recursive-descent AST supporting arbitrary parenthesized sub-paths (e.g., `/a/(b/x | c/y)/df`). Because sub-expressions can then be evaluated relative to any `elt_idx`, this also unlocks multi-step/branching existence predicates (`/*[a/b/c]`, `/*[sub/(x|y)]`) and relative-path metadata comparisons on predicate LHS (`/*[sub/@@length > 10]`, `/*[fit/coefs/@@type = 'REALSXP']`) almost for free.
- [ ] Support `TRUE`/`FALSE` (and optionally `true`/`false`) RHS literal aliases in `consume_value` for boolean index fields (`@@is_obj`, `@@is_s4`), mapping to `1`/`0` (unambiguous on the RHS of comparison operators since bare child names are not valid RHS values).
- [x] Decide on root path round-tripping: currently `"/."` addresses root while bare `"/"` fails with `RDSI_FORMAT_ERR` in `parse_path_step`, yet `print_resolved_rdsipath` and `rdsi_all_elt_paths` emit `"/"` for root—either accept bare `"/"` in `rdsipath_parse` or emit `"/."` for root.
- [ ] (Maybe) Add a `@@type_id` (integer `SEXPTYPE` code) comparison field alongside string `@@type` for direct numeric matching without overloading `@@type`.

## Traversal (`src/accessrds.c`)
- [x] Deduplicate cursors in `traverse_step` / `elt_full_subtree` using `calloc(n_elts, sizeof(bool))` `seen[]` for multi-cursor `DESCENDENT` (`//`) and `PARENT` (`..`).
- [ ] (Maybe / perf) Replace `bool *seen` arrays in `apply_single_rdsipath` / `apply_rdsipath` with a packed `uint64_t` bitset (8× smaller RAM and `calloc`/`memset` footprint; keeps `seen` in L2 cache on 1M+ element indices).
- [ ] (Maybe / perf) Replace the linear scan in `find_ref_event_idx` (`src/extractrds.c`) with a lower-bound binary search on `ref_event_table.events[].voffset` if profiling ever flags extraction planning on `REFSXP`-heavy files.
- [ ] Fix chained positional brackets (e.g. `/*[@class][1]`): currently `step_through_cursor` loops over `scratch_cursors` on the outside and evaluates all `[...]` brackets inside `one_cursor_apply_preds` using each cursor's pre-filter `cursor_idx`, so a positional predicate in a 2nd+ bracket checks original position instead of post-filter survivor position.
  - **Fix (zero extra allocations)**: invert the loops — outer loop over `[...]` bracket groups (delimited by `chain_op == NO_CHAIN`), inner loop over surviving `scratch_cursors[0..scratch_ncursors-1]`, compacting `scratch_cursors` **in place** with a `kept` write index (`if (pass) { if (kept != i) scratch_cursors[kept] = scratch_cursors[i]; kept++; }`), then set `scratch_ncursors = kept` and `break` early if `scratch_ncursors == 0`. Also removes the `if (scratch_cursors[i].index == NULL) continue;` check when copying into `tv_out`.

## Documentation
- [ ] Document the expected deviance between `rdsipath` (XPath node-set semantics) and idiomatic R indexing:
  - `/a/x[1]` and `/a/@foo[1]` filter the **candidate match set** of step `x` / `@foo` to its 1st matched node (returning `x` or `@foo` itself), **not** the 1st element of an atomic vector stored in `x` or `@foo`.
  - `/a/x/[1]` and `/a/@foo/[1]` select the 1st **child** of `x` / `@foo`, which matches nothing on atomic vectors (unlike R, where atomic vectors are indexable with `[1]`). Atomic vector element slicing will be a separate extraction argument rather than part of `rdsipath`.
- [ ] Make it very clear in the docs that **named atomic vectors** (`REALSXP`, `INTSXP`, `LGLSXP`, `STRSXP`, etc.) do **not** index their elements or intern their element names — individual elements of a named atomic vector are not addressable by name (or position) via `rdsipath` (only container children like `VECSXP`/`EXPRSXP` are), though the vector's `@names` attribute itself is still indexed and extractable via `/@names`.
- [ ] Document the 32-bit index limit: **long atomic vectors** (`length >= 2^32`, e.g., `REALSXP`, `INTSXP`, `STRSXP`) are supported, while files with `>= 2^32 - 1` (`UINT32_MAX`) total indexed elements/container children (e.g., long `VECSXP`/`EXPRSXP` lists) or `>= 2^32 - 1` total interned names are unsupported (`RDSI_UNSUPPORTED_ERR`).
- [ ] Document that element names and attribute tags containing **both** `'` and `"` simultaneously cannot be addressed by name in `rdsipath` (no quote escaping): path formatting (`rdsi_str` / `str_lite` / `rdsi_all_elt_paths`) emits positional fallback steps (`/[pos]` for elements, `/@*[pos]` for attributes) instead. Also note that while `/@*[pos]` is deterministic within a given serialization (`.rds`/`.rdsi`), attributes are semantically unordered at the R level and their order is not guaranteed across re-serializations.

## Compressed Stream Support (`zran` & `bgzf`)
- [ ] **Adaptive `zran` seek-table window compression** (disk and/or in-memory):
  - Use the empirical compression ratio `totout / totin` (already known in O(1) at the end of `build_rdsi_index`, or per-span `Δraw / Δcomp` from adjacent `hdr.raw_offset`/`hdr.comp_offset` rows) as a dynamic trigger (e.g. `>= 2.0×`) to skip compression on incompressible files and compress `seek_table` windows on highly compressible files (like `05_string_heavy_gz.rds`, keeping `.rdsi / .rds` bounded at `~32 KiB / span_size`).
  - **Disk-only option** (simplest): compress `seek_table.seek_data` as a single `compress2(..., Z_BEST_SPEED)` blob in `write_rdsi_file` / `uncompress()` in `read_rdsi_file` (leaving all metadata tables uncompressed and human-inspectable).
  - **In-memory option** (also cuts RAM on compressible files with small spans): secondary post-index compaction pass splitting `seek_table` into fixed-stride metadata rows + packed compressed-window pool, with on-the-fly `uncompress()` of the single 32 KiB window in `seek_zran` (~80 µs/seek).
- [ ] **Convert `src/src_tests/gen_bgzf_fixtures.py` to R or bash** (or a built-in C `saveRDS_bgzf` / BGZF writer helper in `indexrds`) so generating BGZF test/benchmark fixtures has no Python dependency.

## Display (`str_lite_index`)
- [ ] Decide whether and how to truncate large attribute lists (`n_attrs > max_kids`) in `str_lite_index`: either plain head/tail `max_kids` truncation, or preserving a small flat whitelist of discoverable attributes (e.g., `class`, `dim`, `names`, `dimnames`, `row.names`, `levels`, `.Environment`, `package`) without introducing class/type-specific display logic.

## Testing & Fixtures
- [ ] Create reproducible generator script(s) (e.g., `src/src_tests/gen_test_fixtures.R`) to recreate existing C test fixtures (`test.rds`, `grow_test.rds`, `lm_test.rds`, `str_dedup_test.rds`, `test_gz.rds`, `zran_multi_gz.rds`, `test_bgzf.rds`, `multi_bgzf.rds`, and `corrupt/*.rds`) or generate clean replacements from checked-in source.
- [ ] Move R-verified value-extraction and R-API tests (e.g. `verify_extracts.R`, `rdsi_extract_atomic_data`, `rdsi_load_index` / `rdsi_save_index` / `rdsi_check_freshness`) into `tests/` so they run automatically under `R CMD check`, keeping `src/src_tests/run_tests.sh` purely C-only.

