# Semantic Mutation Test Specifications

These specs describe **silent semantic mutations** (faults that still compile and return `RDSI_SUCCESS` / `err=0`) used to verify that the test suite (`src/src_tests/accesstest.c` via `./src/src_tests/run_tests.sh`) catches subtle logic regressions rather than only crashing or checking error codes.

Because code drifts across refactors, each mutation is specified by **behavior**, not line numbers.

## Protocol

For each mutation below:
1. Introduce the described fault in the relevant traversal/indexing code.
2. Rebuild `libindexrds.so` via `R CMD SHLIB` and run the suite with `./src/src_tests/run_tests.sh` (test binaries link dynamically against `src/src_tests/bin/libindexrds.so`, so always rebuild the shared library before re-running any test binary).
3. Verify the mutation is **killed**: at least one test fails on its asserted output (not on a compile error or runtime error code). If a mutation survives (0 failures), add a test case that catches it before moving on.
4. Revert the mutation and confirm the full suite passes with 0 failures.

---

## `DESCENDENT` (`//`) Axis Traversal (`src/accessrds.c`)

### M1: Omit `self` from descendant evaluation
- **Semantic fault**: Collect/traverse the subtree starting from `cursor`, but skip applying the step (`CHILD` name/attribute + predicate check) to `cursor` itself — only evaluate strict descendants.
- **Example injection**: In the loop that evaluates `step_through_cursor` over the collected subtree indices (`desc_idxs`), start at index `1` instead of `0`.
- **Expected kills**:
  - Direct children of root under `//` (e.g. `//s4`, `//'s3'`, `//*[@class]`, `//*[first]`).
  - Direct attributes of a non-root cursor under `//` (e.g. `/s4//@a`, `/s4//@class[@package]`, `/*[@class]//@class`).
  - Multi-depth queries that match at both `self` and deeper levels (e.g. `//*[1]`, `//*[2]`, `//@names`) must report fewer matches than expected.

### M2: Drop the first child during subtree expansion
- **Semantic fault**: When expanding a node's children (`first_elt_idx .. first_elt_idx + n_kids - 1`) into the descendant traversal queue/walk, omit the 0-th child (`j = 0`).
- **Example injection**: Start the child-enqueue loop at `j = 1` instead of `j = 0` (or add `1` to `first_elt_idx` and decrement the count).
- **Expected kills**:
  - Root `//` queries whose targets live inside the 1st child of root (e.g. in `grow_test.rds`, `//second`, `//@custom_attr_35`, `//@names` missing nested `139`, `//*[2]` missing `102`, `//[3]` missing `103`).

### M3: Omit attributes from subtree expansion
- **Semantic fault**: Expand a node's `n_kids` children into the descendant traversal, but do not expand its `n_attrib` attribute elements into the queue/walk (so attributes-of-attributes and children-of-attributes are never reached).
- **Example injection**: Disable the `n_attrib` enqueue branch in the subtree expansion loop (e.g. `if (0 && ...)`).
- **Expected kills**:
  - Both root and non-root `//` queries targeting nested attributes (attributes attached to another attribute), such as `//@package`, `//@'package'`, `/s4//@package`, and `/*[@class]//@package` (where `@package` is an attribute on `@class` of `/s4`).

---

## RDS Indexing & Golden Table Output (`src/indexrds.c`)

Target test suites: `./src/src_tests/run_tests.sh` sections 1 (golden `indextest` diffs against `src/src_tests/data/test.rds.expected` and `src/src_tests/data/grow_test.rds.expected`), 2 (corrupt RDS tests), and 4 (`validatetest`).

### I1: Omit `parent_idx` back-patching on nested attribute elements
- **Semantic fault**: When reserving permanent `elt_table` rows for `scratch_rows` in `read_attribs`, skip updating `parent_idx` on direct children and sub-attributes of those attribute rows (leaving `parent_idx = RDSI_NO_IDX`).
- **Example injection**: Disable the post-`elt_reserve_rows` back-patching loop in `read_attribs`.
- **Expected kills**:
  - Golden diff on `test.rds.expected` (nested attribute `elt[19]` `@package` loses `parent=21`).
  - `validatetest` on `test.rds` (fails child/attribute `parent_idx` invariant).
  - `accesstest` `PARENT` queries from nested attributes (`/s4/@class/@package/../..`).

### I2: Drop attribute indexing while still consuming attribute bytes
- **Semantic fault**: Still advance the stream past attributes (so exact EOF is preserved and `first_error.code == 0`), but pass `index_attrs = false` or discard `first_attr_elt_idx` / `n_attrib` on `S4SXP` or atomic/list vectors.
- **Example injection**: In `read_item_content`, pass `false` for `index_attrs` in one of the `read_attribs` calls (e.g. `S4SXP` or the atomic-vector tail).
- **Expected kills**:
  - Golden diff on `test.rds.expected` (`n_elts`, `s3`/`s4` `attrs=...`) and/or `grow_test.rds.expected` (`elt[1]`'s 36 attributes).
  - `accesstest` attribute queries (`/s3/@class`, `/s4/@a`, `/*[first]/@custom_attr_35`).

### I3: Skip `ref_row_add` when `skip == true`
- **Semantic fault**: Omit adding `SYMSXP`, `ENVSXP`, or `NAMESPACESXP` entries to `ref_table` when indexing in skip mode (e.g. guarding `ref_row_add` with `if (!skip)` or `if (row_out)`), desynchronizing 1-based `REFSXP` indices from R's serialization stream.
- **Example injection**: Guard `ref_row_add` inside `case SYMSXP:` with `if (!skip)`.
- **Expected kills**:
  - Golden diff on `test.rds.expected` and `grow_test.rds.expected` (`n_refs`, `names_ref_idx`, `Ref Table`, `@tag` names).
  - `validatetest` (`ref_index` / `attr_tag_ref_idx` invariants).

### I4: Corrupt `payload_end_voffset` or `attrib_start_voffset` while still reaching EOF
- **Semantic fault**: Record `payload_end_voffset` after attributes have been read (instead of at the boundary between payload and attributes), or omit setting `attrib_start_voffset`, while still consuming the full stream cleanly.
- **Example injection**: Move `new_row.payload_end_voffset = stream->position(stream);` after `read_attribs` for `VECSXP` or atomic vectors.
- **Expected kills**:
  - Golden diff on `test.rds.expected` and `grow_test.rds.expected` (`voff=[..., ...)` / `attr=[..., ...)` columns).
  - `validatetest` (payload/attribute offset boundary checks).

### I5: Bypass `names` fast-path capture into `name_table`
- **Semantic fault**: Consume a container's `names` `STRSXP` attribute via the generic attribute path without populating `name_table` / `first_names_idx` (still reaching exact EOF with `first_error.code == 0`).
- **Example injection**: Disable the `capture_names && is_names && RDS_SXPTYPE(car_flags) == STRSXP` branch in `read_attribs`.
- **Expected kills**:
  - Golden diff on `test.rds.expected` (`n_names=17` → `0`, missing `names_idx=0`, empty `Name Table`) and `grow_test.rds.expected` (`n_names=103` → `0`).
  - `accesstest` named-child queries (`/int`, `/s4`, `/element_name_100_pad`).

### I6: Bypass build-time `REFSXP` bounds / kind validation
- **Semantic fault**: Remove the `ref_idx == 0`, `ref_idx > n_refs`, or `ref_kind != SYMSXP` validation in `read_item_content` (`case REFSXP:`) or `read_attribs` (attribute tag `REFSXP`).
- **Example injection**: Disable the `cur_ref_idx == 0` check in `case REFSXP:`.
- **Expected kills**:
  - Corrupt RDS test `src/src_tests/data/corrupt/08_bad_ref_zero.rds` (must fail with `code=-3 off=35`).

---

## RDSIPath Parser (`src/rdsipath.c`)

Target test suite: `./src/src_tests/run_tests.sh` section 3 (`pathtest -v` + golden AST diff against `src/src_tests/data/pathtest.expected`).

### P1: Allow `@@` index fields as a path step name
- **Semantic fault**: Accept `num_ats == 2` (`@@field`) as a child/step name in `parse_path_step` instead of rejecting it.
- **Example injection**: Remove the `new_step.name.num_ats == 2` rejection right after `consume_name` in `parse_path_step`.
- **Expected kills**:
  - `ERR: @@ as child name` (`"/a/@@length"`) and `ERR: @@ child + pos pred` (`"/a/@@length[1]"`).

### P2: Allow `[@@field]` as an existence predicate
- **Semantic fault**: Accept a bare `@@field` with no comparison operator as an existence predicate instead of rejecting it.
- **Example injection**: Disable the `lhs_name.num_ats == 2` rejection inside the `check_predicate_end == 0` branch of `consume_predicate`.
- **Expected kills**:
  - `ERR: @@ existence pred` (`"//*[@@type]"`).

### P3: Allow single-`@` index field names in comparison predicates
- **Semantic fault**: Accept `num_ats == 1` (`@length = 5`) on the LHS of comparison predicates for non-interned attributes.
- **Example injection**: Change `lhs_name.num_ats == 2` to `lhs_name.num_ats >= 1` in `consume_predicate`.
- **Expected kills**:
  - `ERR: single-@ @length cmp` (`"//*[@length = 5]"`).

### P4: Drop `.hidden` / `..1` dot-name disambiguation vs. `HERE` / `PARENT`
- **Semantic fault**: Match leading `.` or `..` as `RDSI_HERE` / `RDSI_PARENT` without checking whether the next character continues a valid R identifier.
- **Example injection**: Remove the `!is_name_char(next2[1], false)` guard on the `RDSI_HERE` branch in `parse_path_step`.
- **Expected kills**:
  - `R dot/underscore names` (`"/df/Sepal.Length/.hidden/..1"`).

### P5: Match 1-character comparison operators before 2-character ones
- **Semantic fault**: Check `>` before `>=` (or `<` before `<=`, `=` before `==`) in `consume_predicate_op`, leaving a stray `=` in the stream.
- **Example injection**: Swap the `>` and `>=` branches in `consume_predicate_op`.
- **Expected kills**:
  - `gt / gte / lt / lte`, `whitespace tolerance`, `all comparable @@ fields`, and `quoted comparable @@`.

---

## Comparison Predicates (`src/accessrds.c`)

Target test suite: `./src/src_tests/run_tests.sh` section 5 (`src/src_tests/accesstest.c`).

### C1: Ignore `PATHNEQUAL` (`!=`) on same-length string comparisons
- **Semantic fault**: Return `cmpres == 0` for both `PATHEQUAL` and `PATHNEQUAL` in `pred_string_comp` (failing to invert `!=` when string lengths match).
- **Example injection**: Replace `*out = (pred.op == PATHEQUAL && cmpres == 0) || (pred.op == PATHNEQUAL && cmpres != 0);` with `*out = (cmpres == 0);`.
- **Expected kills**:
  - `@@type !=` tests with matching-length strings (`/s4//@a[@@type != 'STRSXP']`, `/s4//@a[@@type != 'INTSXP']`, `/s3/@class[@@type != 'INTSXP']`, `/s3/@class[@@type != 'STRSXP']`).

### C2: Off-by-one boundary on `PATHGEQTHAN` (`>=` → `>`)
- **Semantic fault**: Evaluate `PATHGEQTHAN` as strict `>` instead of `>=` in `pred_num_comp`.
- **Example injection**: Change `elt_val >= pred.rhs.num_val` to `elt_val > pred.rhs.num_val` in `case PATHGEQTHAN:`.
- **Expected kills**:
  - Boundary-equality `>=` tests (`/*[@@length >= 2]`, `/*[@@n_attrib >= 2]`, `/*[@@length >= 2][@@nbytes < 20]`, `/*[@@is_obj = 1][@@n_attrib >= 2]/@a`, `/*[@@n_kids = 3 or @@n_attrib >= 36]`).

### C3: Conflate `PRED_IS_S4` with `PRED_IS_OBJ`
- **Semantic fault**: Return `RDS_ISOBJ(packed_flags)` instead of `RDS_ISS4(packed_flags)` for `PRED_IS_S4` in `elt_field_attrib_val`, misclassifying S3 objects as S4.
- **Example injection**: Change `RDS_ISS4(elt_row.packed_flags)` to `RDS_ISOBJ(elt_row.packed_flags)` in `case PRED_IS_S4:`.
- **Expected kills**:
  - S3/S4 discrimination tests (`/*[@@is_s4 = 1]`, `/*[@@is_obj = 1 and @@is_s4 = 0]`, `/*[@@is_obj = 1 and @@is_s4 != 0]`, `/*[@@is_s4 = 1]/@a`, `/*[@@is_obj = 1 and @@is_s4 = 0]/@class`).

### C4: Allow ordering operators (`>`, `<=`) on boolean fields
- **Semantic fault**: Omit the equality-only operator guard in `pred_bool_comp`.
- **Example injection**: Disable `if (!(pred.op == PATHEQUAL || pred.op == PATHNEQUAL)) return -1;` in `pred_bool_comp`.
- **Expected kills**:
  - `ERR: bool > operator` (`/*[@@is_s4 > 0]`) and `ERR: bool <= operator` (`/*[@@is_obj <= 1]`).

### C5: Skip `NUMVAL` RHS type check in `pred_num_comp`
- **Semantic fault**: Omit `if (pred.rhs.type != NUMVAL) return -1;` in `pred_num_comp`, allowing string RHS values to silently compare against `num_val == 0`.
- **Example injection**: Disable `if (pred.rhs.type != NUMVAL) return -1;` in `pred_num_comp`.
- **Expected kills**:
  - `ERR: num field str rhs` (`/*[@@length = 'foo']`) and `ERR: bool str rhs` (`/*[@@is_s4 = 'true']`).

### C6: Compute `PRED_NBYTES` from `length` instead of payload voffsets
- **Semantic fault**: Return `elt_row.length` instead of `payload_end_voffset - payload_start_voffset` for `PRED_NBYTES` in `elt_field_attrib_val`.
- **Example injection**: Change `case PRED_NBYTES:` to return `(int64_t) elt_row.length`.
- **Expected kills**:
  - `@@nbytes` tests (`/*[@@nbytes >= 100]`, `/*[@@nbytes < 10]`, `/*[@@length >= 2][@@nbytes < 20]`, `/*[@@n_kids = 3]//@custom_attr_35[@@nbytes = 12]`).
