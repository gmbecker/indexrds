# TODO

## Error Handling
- [ ] Extend `rdsi_return_t` in `src/indexrds.h` with specific `rdsipath` parse/evaluation error codes (e.g. `RDSI_PATH_BAD_AXIS`, `RDSI_PATH_BAD_NAME`, `RDSI_PATH_BAD_PRED`, `RDSI_PATH_BAD_OP`, `RDSI_PATH_SYNTAX_ERR` in the `-10..-19` range) and update `src/rdsipath.c` to return them instead of generic `-1`.
- [ ] Consider recording parse error offset/message on `rdsipath_stream_t` for C/R error reporting (`rdsi_strerror(rdsi_return_t)` is now implemented).

## Parser (`src/rdsipath.c`)
- [ ] (Maybe) Larger AST rewrite (~300–450 lines): replace the flat `step_table`/`pred_table` representation with a recursive-descent AST supporting arbitrary parenthesized sub-paths (e.g., `/a/(b/x | c/y)/df`), multi-step/branching existence predicates (`/*[a/b/c]`, `/*[sub/(x|y)]`), and relative-path metadata comparisons on predicate LHS (`/*[sub/@@length > 10]`, `/*[fit/coefs/@@type = 'REALSXP']`).
- [ ] Support `TRUE`/`FALSE` (and optionally `true`/`false`) RHS literal aliases in `consume_value` for boolean index fields (`@@is_obj`, `@@is_s4`), mapping to `1`/`0` (unambiguous on the RHS of comparison operators since bare child names are not valid RHS values).
- [ ] (Maybe) Add a `@@type_id` (integer `SEXPTYPE` code) comparison field alongside string `@@type` for direct numeric matching without overloading `@@type`.
- [x] **[High Priority]** Support both top-level path union (`/a/b/df | /a/c/df`) and step-level name alternation (`/a/(b|c)/df`) in `RDSIPath` (implemented via the lean flat-table option: top-level `|` splitting + `seen[]` dedup in `apply_rdsipath`, plus `name_table` / `first_name_offset` / `n_names` for `(b|c)` alternation).
- [x] Decide on root path round-tripping: currently `"/."` addresses root while bare `"/"` fails with `RDSI_FORMAT_ERR` in `parse_path_step`, yet `print_resolved_rdsipath` and `rdsi_all_elt_paths` emit `"/"` for root—either accept bare `"/"` in `rdsipath_parse` or emit `"/."` for root.

## Traversal (`src/accessrds.c`)
- [ ] (Maybe / perf) Replace `bool *seen` arrays in `apply_single_rdsipath` / `apply_rdsipath` with a packed `uint64_t` bitset (8× smaller RAM and `calloc`/`memset` footprint; keeps `seen` in L2 cache on 1M+ element indices).
- [x] (Maybe / perf) Replace the linear scan in `find_ref_event_idx` (`src/extractrds.c`) with a lower-bound binary search on `ref_event_table.events[].voffset` if profiling ever flags extraction planning on `REFSXP`-heavy files.
- [x] Deduplicate cursors in `traverse_step` / `elt_full_subtree` using `calloc(n_elts, sizeof(bool))` `seen[]` for multi-cursor `DESCENDENT` (`//`) and `PARENT` (`..`).
- [x] Fix chained positional brackets (e.g. `/*[@class][1]`): implemented via `do_one_pred_block` with outer loop over `[...]` groups and `alive_pos` tracking surviving candidates.

## Documentation
- [ ] Make it very clear in the docs that **named atomic vectors** (`REALSXP`, `INTSXP`, `LGLSXP`, `STRSXP`, etc.) do **not** index their elements or intern their element names — individual elements of a named atomic vector are not addressable by name (or position) via `rdsipath` (only container children like `VECSXP`/`EXPRSXP` are), though the vector's `@names` attribute itself is still indexed and extractable via `/@names`.
- [ ] (Minor doc follow-up) Note `/@*[pos]` fallback for attribute tags containing both `'` and `"` and that attribute order is deterministic within a serialization but not guaranteed across re-serializations.
- [ ] Fix inaccurate/stale lack-of-support claims found in doc audit: `vignettes/rdsipath.Rmd` (`*[counts]` direct child existence *is* supported; add examples), stale comments in `src/rdsipath.c` (S4 slots comment, single-`@` intern comment) and `src/indexrds.h` (`<=` vs `<` for `INTERN_NAMES_CUTOFF`), and outdated future-tense roadmap in `README.md`.
- [x] Document the expected deviance between `rdsipath` (XPath node-set semantics) and idiomatic R indexing (covered in `R/indexrds.R` `rdsi_extract_objs` and `vignettes/rdsipath.Rmd`).
- [x] Document the 32-bit index limit: **long atomic vectors** (`length >= 2^32`) are supported, while files with `>= UINT32_MAX` indexed objects are unsupported (covered in `R/indexrds.R` `rdsi_extract_objs`).
- [x] Document that element names containing **both** `'` and `"` simultaneously cannot be addressed by name in `rdsipath` and fall back to positional steps (`/[pos]`) (covered in `R/indexrds.R` and `vignettes/rdsipath.Rmd`).

## Compressed Stream Support (`zran` & `bgzf`)
- [ ] **BGZF-compressed `.rdsi` sidecar files + section-level seeking (Tier 1) & optional row-level seeking (Tier 2):**
  - Add a small `bgzf_writer_t` (~40–50 lines using `zlib` `deflateInit2(..., -15)` + 18-byte BGZF header + 8-byte CRC32/ISIZE trailer + 28-byte EOF block) so `.rdsi` files can be written as standard BGZF (cuts SEXP-dense indices like `rtables` ~4×–10× and `zran` windows ~2×–4×; also reusable for `saveRDS_bgzf`/fixtures below).
  - Switch `read_rdsi_file()` in `src/rdsi_files.c` from `FILE *fp`/`fread` to `rdsi_input_t *`, reusing `bgzf_stream_t`, `read_bgzf()`, `seek_bgzf()`, and auto-detecting BGZF vs. uncompressed `.rdsi`.
  - **Tier 1 (section-level skipping):** Flush each major table on its own BGZF block boundary and store section compressed file offsets (`coffset`) in a deterministic stored (`level = 0`) BGZF block 0 (or footer). Unlocks header-only freshness checks, skipping `seek_table`/`ref_event_table` on `str_indexRDS()` and path queries, and on-demand `zran` window reads during extraction.
  - **Tier 2 (optional, later — row-level seeking):** Embed a `rdsi_bgzf_point_t` seek table for the `.rdsi` itself in the footer and reuse `seek_bgzf()` + a small multi-block LRU cache (4–8 × 64 KB blocks) behind a table row-getter for O(depth) cold-start lookups and shallow `str_indexRDS()` on massive indices.
- [ ] **Adaptive `zran` seek-table window compression** (disk and/or in-memory):
  - Use the empirical compression ratio `totout / totin` (already known in O(1) at the end of `build_rdsi_index`, or per-span `Δraw / Δcomp` from adjacent `hdr.raw_offset`/`hdr.comp_offset` rows) as a dynamic trigger (e.g. `>= 2.0×`) to skip compression on incompressible files and compress `seek_table` windows on highly compressible files (like `05_string_heavy_gz.rds`, keeping `.rdsi / .rds` bounded at `~32 KiB / span_size`).
  - **Disk-only option** (simplest): compress `seek_table.seek_data` as a single `compress2(..., Z_BEST_SPEED)` blob in `write_rdsi_file` / `uncompress()` in `read_rdsi_file` (leaving all metadata tables uncompressed and human-inspectable).
  - **In-memory option** (also cuts RAM on compressible files with small spans): secondary post-index compaction pass splitting `seek_table` into fixed-stride metadata rows + packed compressed-window pool, with on-the-fly `uncompress()` of the single 32 KiB window in `seek_zran` (~80 µs/seek).
- [x] **Convert `src/src_tests/gen_bgzf_fixtures.py` to R or bash** (now pure base R in `src/src_tests/gen_test_fixtures.R`, removing the Python dependency).

## Display (`str_lite_index`)
- [ ] Decide whether and how to truncate large attribute lists (`n_attrs > max_kids`) in `str_lite_index`: either plain head/tail `max_kids` truncation, or preserving a small flat whitelist of discoverable attributes (e.g., `class`, `dim`, `names`, `dimnames`, `row.names`, `levels`, `.Environment`, `package`) without introducing class/type-specific display logic.

## Testing & Fixtures
- [x] Create unified reproducible fixture generator script (`src/src_tests/gen_test_fixtures.R`) covering all non-corrupt fixtures, BGZF fixtures (pure R), golden `.rdsi` files, and all `corrupt/01..14` fixtures.
- [x] Move R-verified value-extraction and R-API tests (e.g. `verify_extracts.R`, `rdsi_extract_atomic_data`, `rdsi_load_index` / `rdsi_save_index` / `rdsi_check_freshness`) into `tests/` so they run automatically under `R CMD check`, keeping `src/src_tests/run_tests.sh` purely C-only.

