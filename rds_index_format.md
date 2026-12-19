

# 1. header material
```
magic: char[4]
endian: uint8_t (1 little, 0 big)
index_version: uint32_t
seek_mode: uint32_t (0: raw, 1: zran, 2: bgzf)
seek_table_offset: uint64_t (UINT64_MAX if raw seek mode)
target_size: uint64_t (file_size)
target_mtime: int64_t (mtime)
Serialization_mode: uint8_t ('A', 'X', 'B')
Serialization format version: int32_t
Writer version: int32_t (maj*65536 + min*256 + patch)
Min reader vers: int32_t (same format)
Encoding byte len: int32_t
Encoding: uint8_t[Encoding byte len]
serialization_type: int32_t (0: rda, 1: rds)
ref_table_offset: uint64_t
string_pool_offset: uint64_t
elt_table_offset: uint64_t
data_start_offset: uint64_t
```

# 2. Ref Table
n_refs: int64_t
ref_index: int64_t
ref_kind: uint8_t
str_pool_offset: uint64_t (UINT64_MAX for non-string lookups)
str_nbytes: int64_t (-1 for non-string lookups)
ref_voffset: uint64_t (UINT64_MAX for strings)

# 3 Elements (flat offset lookup table)
n_elt_rows: int64_t (total rows in  element table, 1 for current object + num of kids)
packed_flags: uint32_t
length: int64_t (object XLENGTH)
name_table_offset: uint64_t (UINT64_MAX for unnamed)
attrib_voffset: uint64_t (UINT64_MAX for no attributes)
start_voffset: uint64_t
end_voffset: uint64_t
first_elt_voffset: uint64_t
first_elt_idx: uint64_t
n_elts: int64_t

## 3b Names table structure
n_names: int64_t
str_pool_offsets: uint64_t[n_names]
nbytes: int64_t[n_names]

# 4 Global Inlined_string_pool
pool_nbytes: int64_t
pool_data: uint8_t[pool_nbytes]

# 5 Seek Table
seek_mode: uint32_t (0: raw, 1: zran, 2: bgzf)
seek_row_bytes: int64_t
nblocks: int64_t
seek_data: uint8_t[seek_row_bytes * nblocks]



# Appendix: Minimal Comprehensive Serialization Test Object

The following R object exercises nearly every mechanism in `src/main/serialize.c` (header, all 6 atomic vector types + `NA`, ASCII/UTF-8 `CHARSXP`, `ALTREP_SXP`, S3 `OBJECT` + `HAS_ATTR`, S4 `OBJSXP`, `VECSXP` trailing attributes, pairlists/language/expressions, `ENVSXP` + `PROMSXP` + `UNBOUNDVALUE_SXP` + `BASEENV_SXP`, `NAMESPACESXP`, `REFSXP` on both `SYMSXP` and `ENVSXP`, uncompiled `CLOSXP` + `MISSINGARG_SXP`, compiled `BCODESXP`, and `BUILTINSXP`/`SPECIALSXP`) with minimal waste elements (~250 lines / ~930 bytes in ASCII v3):

```r
compiler::enableJIT(0)

e <- new.env(hash = FALSE, parent = baseenv())
delayedAssign("p", 1L, assign.env = e)   # PROMSXP + UNBOUNDVALUE_SXP inside ENVSXP

f <- function(x) x
environment(f) <- e                      # shares `e` via REFSXP
fc <- compiler::cmpfun(f)                # minimal BCODESXP

methods::setClass("S", slots = c(a = "integer"))
s4 <- methods::new("S", a = 1L)          # minimal OBJSXP (S4)

obj <- list(
  nil  = NULL,                           # NILVALUE_SXP (254)
  lgl  = c(TRUE, NA),                    # LGLSXP (10) + NA
  int  = c(1L, NA),                      # INTSXP (13) + NA
  dbl  = c(1.5, NA),                     # REALSXP (14) + NA
  cplx = 1 + 2i,                         # CPLXSXP (15)
  chr  = c("a", "é", NA),                # STRSXP (16) + ASCII/UTF-8 CHARSXP (9) + NA_STRING (-1)
  raw  = as.raw(255),                    # RAWSXP (24) hex byte
  alt  = 1:3,                            # ALTREP_SXP (238) compact_intseq
  s3   = structure(1L, class = "k"),     # OBJECT (256) + HAS_ATTR (512)
  s4   = s4,                             # OBJSXP (25) + S4_OBJECT_MASK + slots-only body
  expr = expression(x + 1),              # EXPRSXP (20) + LANGSXP (6) + LISTSXP (2) + SYMSXP (1)
  env  = e,                              # ENVSXP (4) + BASEENV_SXP (241) + PROMSXP (5) -> ref[k]
  ns   = asNamespace("stats"),           # NAMESPACESXP (249)
  fn   = f,                              # CLOSXP (3) + REFSXP(e) + MISSINGARG_SXP (251) + REFSXP(x)
  bc   = fc,                             # BCODESXP (21) + REFSXP(e) + expressionsIndex
  prim = sum,                            # BUILTINSXP (8)
  spec = `if`                            # SPECIALSXP (7)
)

## Inspect ASCII serialization:
cat(rawToChar(serialize(obj, NULL, ascii = TRUE)))
```

| Format Mechanism | Illustrated By |
|---|---|
| **v3 header** (`A`, version, R versions, `UTF-8`) | Stream header |
| **Vector `ATTRIB` written *after* payload** | Outer named `obj` (`VECSXP` + `HAS_ATTR` + `names`) |
| **Pairlist `ATTRIB`/`TAG` written *before* `CAR`/`CDR`** | `e`'s `FRAME`, `f`'s `FORMALS`, `expr` call |
| **All 6 atomic vector types + `NA` encodings** | `lgl`, `int`, `dbl`, `cplx`, `chr`, `raw` |
| **`CHARSXP` encoding bits (`ASCII` vs. `UTF8`) & `NA_STRING`** | `chr = c("a", "é", NA)` |
| **`ALTREP_SXP` (`info`, `state`, `attrib`)** | `alt = 1:3` |
| **S3 (`OBJECT` + `HAS_ATTR`) vs. S4 (`OBJSXP` + `S4_OBJECT_MASK`)** | `s3`, `s4` |
| **`ENVSXP` + `PROMSXP` + `UNBOUNDVALUE_SXP` + `BASEENV_SXP`** | `env = e` (with `delayedAssign`) |
| **`NAMESPACESXP`** | `ns = asNamespace("stats")` |
| **`REFSXP` deduplication on both `SYMSXP` and `ENVSXP`** | `fn` & `bc` reusing `e` and `x` |
| **`CLOSXP` (uncompiled) + `MISSINGARG_SXP`** | `fn = f` |
| **`BCODESXP` (code `INTSXP`, `consts`, `expressionsIndex`)** | `bc = fc` |
| **`BUILTINSXP` & `SPECIALSXP`** | `prim = sum`, `spec = `if`` |

# Appendix: Minimal Comprehensive Serialization Test Object

The following R object exercises nearly every mechanism in `src/main/serialize.c` (header, all 6 atomic vector types + `NA`, ASCII/UTF-8 `CHARSXP`, `ALTREP_SXP`, S3 `OBJECT` + `HAS_ATTR`, S4 `OBJSXP`, `VECSXP` trailing attributes, pairlists/language/expressions, `ENVSXP` + `PROMSXP` + `UNBOUNDVALUE_SXP` + `BASEENV_SXP`, `NAMESPACESXP`, `REFSXP` on both `SYMSXP` and `ENVSXP`, uncompiled `CLOSXP` + `MISSINGARG_SXP`, compiled `BCODESXP`, and `BUILTINSXP`/`SPECIALSXP`) with minimal waste elements (~250 lines / ~930 bytes in ASCII v3):

```r
compiler::enableJIT(0)

e <- new.env(hash = FALSE, parent = baseenv())
delayedAssign("p", 1L, assign.env = e)   # PROMSXP + UNBOUNDVALUE_SXP inside ENVSXP

f <- function(x) x
environment(f) <- e                      # shares `e` via REFSXP
fc <- compiler::cmpfun(f)                # minimal BCODESXP

methods::setClass("S", slots = c(a = "integer"))
s4 <- methods::new("S", a = 1L)          # minimal OBJSXP (S4)

obj <- list(
  nil  = NULL,                           # NILVALUE_SXP (254)
  lgl  = c(TRUE, NA),                    # LGLSXP (10) + NA
  int  = c(1L, NA),                      # INTSXP (13) + NA
  dbl  = c(1.5, NA),                     # REALSXP (14) + NA
  cplx = 1 + 2i,                         # CPLXSXP (15)
  chr  = c("a", "é", NA),                # STRSXP (16) + ASCII/UTF-8 CHARSXP (9) + NA_STRING (-1)
  raw  = as.raw(255),                    # RAWSXP (24) hex byte
  alt  = 1:3,                            # ALTREP_SXP (238) compact_intseq
  s3   = structure(1L, class = "k"),     # OBJECT (256) + HAS_ATTR (512)
  s4   = s4,                             # OBJSXP (25) + S4_OBJECT_MASK + slots-only body
  expr = expression(x + 1),              # EXPRSXP (20) + LANGSXP (6) + LISTSXP (2) + SYMSXP (1)
  env  = e,                              # ENVSXP (4) + BASEENV_SXP (241) + PROMSXP (5) -> ref[k]
  ns   = asNamespace("stats"),           # NAMESPACESXP (249)
  fn   = f,                              # CLOSXP (3) + REFSXP(e) + MISSINGARG_SXP (251) + REFSXP(x)
  bc   = fc,                             # BCODESXP (21) + REFSXP(e) + expressionsIndex
  prim = sum,                            # BUILTINSXP (8)
  spec = `if`                            # SPECIALSXP (7)
)

## Inspect ASCII serialization:
cat(rawToChar(serialize(obj, NULL, ascii = TRUE)))
```

| Format Mechanism | Illustrated By |
|---|---|
| **v3 header** (`A`, version, R versions, `UTF-8`) | Stream header |
| **Vector `ATTRIB` written *after* payload** | Outer named `obj` (`VECSXP` + `HAS_ATTR` + `names`) |
| **Pairlist `ATTRIB`/`TAG` written *before* `CAR`/`CDR`** | `e`'s `FRAME`, `f`'s `FORMALS`, `expr` call |
| **All 6 atomic vector types + `NA` encodings** | `lgl`, `int`, `dbl`, `cplx`, `chr`, `raw` |
| **`CHARSXP` encoding bits (`ASCII` vs. `UTF8`) & `NA_STRING`** | `chr = c("a", "é", NA)` |
| **`ALTREP_SXP` (`info`, `state`, `attrib`)** | `alt = 1:3` |
| **S3 (`OBJECT` + `HAS_ATTR`) vs. S4 (`OBJSXP` + `S4_OBJECT_MASK`)** | `s3`, `s4` |
| **`ENVSXP` + `PROMSXP` + `UNBOUNDVALUE_SXP` + `BASEENV_SXP`** | `env = e` (with `delayedAssign`) |
| **`NAMESPACESXP`** | `ns = asNamespace("stats")` |
| **`REFSXP` deduplication on both `SYMSXP` and `ENVSXP`** | `fn` & `bc` reusing `e` and `x` |
| **`CLOSXP` (uncompiled) + `MISSINGARG_SXP`** | `fn = f` |
| **`BCODESXP` (code `INTSXP`, `consts`, `expressionsIndex`)** | `bc = fc` |
| **`BUILTINSXP` & `SPECIALSXP`** | `prim = sum`, `spec = `if`` |
