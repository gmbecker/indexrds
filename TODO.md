# TODO

## Error Handling
- [ ] Extend `rdsi_return_t` in `src/indexrds.h` with specific `rdsipath` parse/evaluation error codes (e.g. `RDSI_PATH_BAD_AXIS`, `RDSI_PATH_BAD_NAME`, `RDSI_PATH_BAD_PRED`, `RDSI_PATH_BAD_OP`, `RDSI_PATH_SYNTAX_ERR` in the `-10..-19` range) and update `src/rdsipath.c` to return them instead of generic `-1`.
- [ ] Consider recording parse error offset/message on `rdsipath_stream_t` and adding an `rdsi_strerror(rdsi_return_t)` helper for C/R error reporting.

## Parser (`src/rdsipath.c`)
- [ ] Support `TRUE`/`FALSE` (and optionally `true`/`false`) RHS literal aliases in `consume_value` for boolean index fields (`@@is_obj`, `@@is_s4`), mapping to `1`/`0` (unambiguous on the RHS of comparison operators since bare child names are not valid RHS values).
- [ ] Decide on root path round-tripping: currently `"/."` addresses root while bare `"/"` fails with `RDSI_FORMAT_ERR` in `parse_path_step`, yet `print_resolved_rdsipath` and `rdsi_all_elt_paths` emit `"/"` for root—either accept bare `"/"` in `rdsipath_parse` or emit `"/."` for root.

## Traversal (`src/accessrds.c`)
- [ ] Deduplicate cursors in `traverse_cursors` when a step can produce duplicate `elt_pos` matches — specifically:
  - Overlapping subtrees on `DESCENDENT` (`//`) after a multi-cursor step where one cursor is an ancestor of another (e.g. `//*//a`).
  - Shared parents on `PARENT` (`..`) from multiple sibling cursors (e.g. `/*/..`).
  - **Option 1 — Shared `seen` bitset for `DESCENDENT`**: when `step.axis == DESCENDENT` and `tv_in.ncursors > 1`, run a single BFS seeded with all `tv_in` cursors using a `calloc((n_elts + 7) / 8, 1)` bitset, skipping any `elt_pos` already marked. Both deduplicates and prevents quadratic re-traversal on nested `//*//*` ($O(N)$ time, 1 bit/element).
  - **Option 2 — Sort + in-place unique on `elt_pos`**: at the end of `traverse_cursors` (when `result->ncursors > 1` and `step.axis == DESCENDENT || step.name.type == PARENT`), `qsort` `result->cursor_table` by `elt_pos` and compact duplicates in place. Also fixes `/*/..` duplicates and restores document order, though does not prune redundant BFS work on `//*//*`.
- [ ] Fix chained positional brackets (e.g. `/*[@class][1]`): currently `step_through_cursor` loops over `scratch_cursors` on the outside and evaluates all `[...]` brackets inside `one_cursor_apply_preds` using each cursor's pre-filter `cursor_idx`, so a positional predicate in a 2nd+ bracket checks original position instead of post-filter survivor position.
  - **Fix (zero extra allocations)**: invert the loops — outer loop over `[...]` bracket groups (delimited by `chain_op == NO_CHAIN`), inner loop over surviving `scratch_cursors[0..scratch_ncursors-1]`, compacting `scratch_cursors` **in place** with a `kept` write index (`if (pass) { if (kept != i) scratch_cursors[kept] = scratch_cursors[i]; kept++; }`), then set `scratch_ncursors = kept` and `break` early if `scratch_ncursors == 0`. Also removes the `if (scratch_cursors[i].index == NULL) continue;` check when copying into `tv_out`.

## Documentation
- [ ] Document the expected deviance between `rdsipath` (XPath node-set semantics) and idiomatic R indexing:
  - `/a/x[1]` and `/a/@foo[1]` filter the **candidate match set** of step `x` / `@foo` to its 1st matched node (returning `x` or `@foo` itself), **not** the 1st element of an atomic vector stored in `x` or `@foo`.
  - `/a/x/[1]` and `/a/@foo/[1]` select the 1st **child** of `x` / `@foo`, which matches nothing on atomic vectors (unlike R, where atomic vectors are indexable with `[1]`). Atomic vector element slicing will be a separate extraction argument rather than part of `rdsipath`.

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

