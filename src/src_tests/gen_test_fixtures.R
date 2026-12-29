#!/usr/bin/env Rscript
# Unified test fixture generator for indexrds.
#
# Regenerates all fixtures under tests/test_data/ (including corrupt/01..14).
#
# Usage:
#   Rscript src/src_tests/gen_test_fixtures.R                    # all sections
#   Rscript src/src_tests/gen_test_fixtures.R core dup_names     # specific sections
#   Rscript src/src_tests/gen_test_fixtures.R --out-dir /tmp/td  # custom output dir
#   Rscript src/src_tests/gen_test_fixtures.R --list             # list sections

args <- commandArgs(trailingOnly = TRUE)

ALL_SECTIONS <- c(
  "core",
  "dup_names",
  "rdata",
  "v2",
  "compressed",
  "bgzf",
  "bz2",
  "xz",
  "corrupt",
  "golden_rdsi"
)

data_dir <- "tests/test_data"
selected <- character(0)
i <- 1L
while (i <= length(args)) {
  a <- args[[i]]
  if (a == "--list") {
    cat(paste(ALL_SECTIONS, collapse = "\n"), "\n")
    quit(status = 0L)
  } else if (a == "--out-dir") {
    if (i == length(args)) stop("--out-dir requires a path argument.")
    i <- i + 1L
    data_dir <- args[[i]]
  } else if (startsWith(a, "-")) {
    stop("Unknown option: ", a)
  } else {
    selected <- c(selected, a)
  }
  i <- i + 1L
}

if (length(selected) == 0L) {
  selected <- ALL_SECTIONS
} else {
  bad <- setdiff(selected, ALL_SECTIONS)
  if (length(bad) > 0L) {
    stop(
      "Unknown section(s): ", paste(bad, collapse = ", "),
      ". Valid sections: ", paste(ALL_SECTIONS, collapse = ", ")
    )
  }
}

run_section <- function(name) name %in% selected

corrupt_dir <- file.path(data_dir, "corrupt")
dir.create(data_dir, recursive = TRUE, showWarnings = FALSE)
dir.create(corrupt_dir, recursive = TRUE, showWarnings = FALSE)

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

# Wrap a single <= 65280-byte raw chunk as a valid BGZF block using base R's
# gzfile() (RFC 1952 gzip with CRC32 + ISIZE) + the 6-byte BC FEXTRA subfield.
bgzf_block <- function(chunk) {
  if (length(chunk) == 0L) {
    # Mandatory 28-byte empty BGZF EOF block
    return(as.raw(c(
      0x1f, 0x8b, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff,
      0x06, 0x00, 0x42, 0x43, 0x02, 0x00, 0x1b, 0x00,
      0x03, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    )))
  }
  tmp <- tempfile(fileext = ".gz")
  on.exit(unlink(tmp), add = TRUE)
  gcon <- gzfile(tmp, open = "wb", compression = 6L)
  writeBin(chunk, gcon)
  close(gcon)
  gz <- readBin(tmp, what = "raw", n = file.info(tmp)$size)
  stopifnot(length(gz) >= 18L, gz[1L] == as.raw(0x1f), gz[2L] == as.raw(0x8b),
            gz[3L] == as.raw(0x08), gz[4L] == as.raw(0x00))
  # Set FEXTRA flag (0x04), OS = 255 (unknown, BGZF convention), insert 8-byte
  # XLEN(2) + "BC"(2) + SLEN(2) + BSIZE(2) immediately after the 10-byte header.
  bsize <- length(gz) + 8L - 1L
  stopifnot(bsize <= 65535L)
  hdr <- gz[1:10]
  hdr[4L] <- as.raw(0x04)
  hdr[10L] <- as.raw(0xff)
  fextra <- as.raw(c(
    0x06, 0x00,                                  # XLEN = 6
    0x42, 0x43,                                  # SI1 = 'B', SI2 = 'C'
    0x02, 0x00,                                  # SLEN = 2
    bitwAnd(bsize, 0xffL), bitwShiftR(bsize, 8L) # BSIZE (uint16 LE)
  ))
  c(hdr, fextra, gz[11:length(gz)])
}

write_bgzf <- function(raw_bytes, out_path, step = 65280L) {
  con <- file(out_path, open = "wb")
  on.exit(close(con), add = TRUE)
  n <- length(raw_bytes)
  pos <- 1L
  while (pos <= n) {
    end <- min(pos + step - 1L, n)
    writeBin(bgzf_block(raw_bytes[pos:end]), con)
    pos <- end + 1L
  }
  writeBin(bgzf_block(raw(0)), con)
}

read_uncompressed_bytes <- function(path) {
  magic <- readBin(path, what = "raw", n = 2L)
  if (length(magic) == 2L && magic[1L] == as.raw(0x1f) && magic[2L] == as.raw(0x8b)) {
    con <- gzfile(path, open = "rb")
    on.exit(close(con), add = TRUE)
    chunks <- list()
    repeat {
      buf <- readBin(con, what = "raw", n = 65536L)
      if (length(buf) == 0L) break
      chunks[[length(chunks) + 1L]] <- buf
    }
    do.call(c, chunks)
  } else {
    readBin(path, what = "raw", n = file.info(path)$size)
  }
}

# ---------------------------------------------------------------------------
# Section 1: core (test.rds, bare_vec.rds, grow_test.rds, lm_test.rds,
#                  str_dedup_test.rds)
# ---------------------------------------------------------------------------
if (run_section("core")) {
  cat("=== Section: core ===\n")

  # 1a. test.rds: 17-element list covering major R SEXPTYPEs (incl. PROMSXP)
  env <- new.env(hash = FALSE, parent = baseenv())
  delayedAssign("p", 1L, eval.env = .GlobalEnv, assign.env = env)
  fn <- function(x) x
  environment(fn) <- env
  bc <- compiler::cmpfun(fn)
  methods::setClass("S", slots = c(a = "integer"), where = .GlobalEnv)
  s4_obj <- methods::new("S", a = 1L)

  test_obj <- list(
    nil  = NULL,
    lgl  = c(TRUE, NA),
    int  = c(1L, NA_integer_),
    dbl  = c(1.5, NA_real_),
    cplx = 1 + 2i,
    chr  = c("a", "\u00e9", NA_character_),
    raw  = as.raw(0xff),
    alt  = 1:3,
    s3   = structure(1L, class = "k"),
    s4   = s4_obj,
    expr = expression(x + 1),
    env  = env,
    ns   = asNamespace("stats"),
    fn   = fn,
    bc   = bc,
    prim = base::sum,
    spec = base::`if`
  )
  saveRDS(test_obj, file.path(data_dir, "test.rds"), compress = FALSE)

  # 1b. bare_vec.rds: gzip-compressed bare integer vector (non-list root)
  bare_vec <- rep(1:5, 5L)
  saveRDS(bare_vec, file.path(data_dir, "bare_vec.rds"), compress = "gzip")

  # 1c. grow_test.rds: 100-element list exercising table growth + 35 attributes
  grow_obj <- as.list(seq_len(100L))
  names(grow_obj) <- sprintf("element_name_%03d_pad", seq_len(100L))
  elt1 <- list(first = 1L, second = 2L, third = 3L)
  for (k in seq_len(35L)) {
    attr(elt1, sprintf("custom_attr_%02d", k)) <- k
  }
  grow_obj[[1L]] <- elt1
  saveRDS(grow_obj, file.path(data_dir, "grow_test.rds"), compress = FALSE)

  # 1d. lm_test.rds: fitted stats::lm object
  set.seed(42L)
  x1 <- rnorm(20L)
  x2 <- rnorm(20L)
  y <- 1 + 2 * x1 - 0.5 * x2 + 0.1 * rnorm(20L)
  df <- data.frame(y = y, x1 = x1, x2 = x2)
  lm_fit <- stats::lm(y ~ x1 + x2, data = df)
  saveRDS(lm_fit, file.path(data_dir, "lm_test.rds"), compress = FALSE)

  # 1e. str_dedup_test.rds: string-pool deduplication & hash-table growth
  grow_keys <- as.list(seq_len(50L))
  names(grow_keys) <- sprintf("k%02d", seq_len(50L))
  str_dedup_obj <- list(
    rep_chr = c("dup_val", "dup_val", "tag_collide", "dup_val", "alpha", "alpha"),
    branch_a = list(
      shared_a = structure(
        1L,
        overlap_attr = 100L,
        only_a = 1L,
        tag_collide = "attr_val"
      ),
      shared_b = 2L,
      tag_collide = 3L
    ),
    branch_b = list(
      shared_a = 10L,
      shared_b = structure(20L, overlap_attr = 200L, only_b = 2L),
      overlap_attr = 30L
    ),
    grow_keys = grow_keys,
    grow_keys_dup = list(k01 = 101L, k25 = 125L, k50 = 150L)
  )
  saveRDS(str_dedup_obj, file.path(data_dir, "str_dedup_test.rds"), compress = FALSE)
}

# ---------------------------------------------------------------------------
# Section 2: dup_names (dup_names.rds)
# ---------------------------------------------------------------------------
if (run_section("dup_names")) {
  cat("=== Section: dup_names ===\n")

  # Top-level list covering:
  #   1..4:  duplicate plain names ("a", "b", "a", "a") -> dup_name_pos 1, 0, 2, 3
  #   5..6:  duplicate quoted names ("a b", "a b") -> dup_name_pos 1, 2
  #   7:     nested container "sub" whose own "a" is unique -> dup_name_pos 0
  #   8..10: empty "" duplicates + NA name -> dup_name_pos 1, 2, 0
  #   11:    larger container (40 elements) with scattered duplicates to exercise hash growth
  big <- as.list(seq_len(40L))
  big_names <- sprintf("k%02d", seq_len(40L))
  big_names[c(2L, 17L, 39L)] <- "dup_big"
  big_names[c(5L, 25L)] <- "other_dup"
  names(big) <- big_names

  b_val <- 2L
  attr(b_val, "plain_attr") <- "ok"
  attr(b_val, "a'b\"c") <- "both_quotes"

  dup_obj <- list(
    1L,
    b_val,
    3L,
    4L,
    5L,
    6L,
    list(a = 10L, b = 20L),
    8L,
    9L,
    10L,
    big
  )
  names(dup_obj) <- c("a", "b", "a", "a", "a b", "a b", "sub", "", "", NA_character_, "big")
  saveRDS(dup_obj, file.path(data_dir, "dup_names.rds"), compress = FALSE)
}

# ---------------------------------------------------------------------------
# Section 3: rdata (test.RData, corrupt/13_bad_rdata_magic.RData)
# ---------------------------------------------------------------------------
if (run_section("rdata")) {
  cat("=== Section: rdata ===\n")

  valid_path <- file.path(data_dir, "test.RData")
  corrupt_path <- file.path(corrupt_dir, "13_bad_rdata_magic.RData")

  env <- new.env(parent = emptyenv())
  env$a <- 1:3
  env$b <- list(x = c(1.5, 2.5), y = "hi")
  save(list = c("a", "b"), envir = env, file = valid_path, compress = FALSE)

  raw_bytes <- readBin(valid_path, what = "raw", n = file.info(valid_path)$size)
  # Corrupt the 3rd byte of the 5-byte RData magic ("RDX3\n" -> "RDZ3\n")
  raw_bytes[3L] <- charToRaw("Z")
  writeBin(raw_bytes, corrupt_path)
}

# ---------------------------------------------------------------------------
# Section 4: v2 (test_v2.rds, test_v2.RData, corrupt/14_unsupported_v1.rds)
# ---------------------------------------------------------------------------
if (run_section("v2")) {
  cat("=== Section: v2 ===\n")

  v2_rds <- file.path(data_dir, "test_v2.rds")
  v2_rda <- file.path(data_dir, "test_v2.RData")
  v1_rds <- file.path(corrupt_dir, "14_unsupported_v1.rds")

  v2_obj <- list(
    int = 1:4,
    dbl = c(1.5, 2.5),
    chr = c("alpha", "beta"),
    s3 = structure(10L, class = c("v2cls", "basecls")),
    nested = list(flag = TRUE, val = 42L)
  )
  saveRDS(v2_obj, v2_rds, version = 2L, compress = FALSE)

  env <- new.env(parent = emptyenv())
  env$x <- 1:3
  env$y <- list(msg = "v2")
  save(list = c("x", "y"), envir = env, file = v2_rda, version = 2L, compress = FALSE)

  # Patch format version (bytes 3..6 in XDR header: 00 00 00 02 -> 00 00 00 01)
  raw_bytes <- readBin(v2_rds, what = "raw", n = file.info(v2_rds)$size)
  stopifnot(identical(raw_bytes[3:6], as.raw(c(0x00, 0x00, 0x00, 0x02))))
  raw_bytes[6L] <- as.raw(0x01)
  writeBin(raw_bytes, v1_rds)
}

# ---------------------------------------------------------------------------
# Section 5: compressed (test_gz.rds, zran_multi_gz.rds)
# ---------------------------------------------------------------------------
if (run_section("compressed")) {
  cat("=== Section: compressed ===\n")

  # 5a. Single-span gzipped copy of test.rds
  saveRDS(
    readRDS(file.path(data_dir, "test.rds")),
    file.path(data_dir, "test_gz.rds"),
    compress = "gzip"
  )

  # 5b. Multi-checkpoint gzipped RDS (~5.6 MB uncompressed: 6 zran checkpoints at
  #     default 1 MiB span, 86 BGZF blocks at 64 KiB). Perturbing every 12th
  #     integer caps DEFLATE match lengths so natural Z_BLOCK boundaries occur
  #     well within every 512 KiB / 1 MiB span while still compressing ~100x.
  set.seed(42L)
  n <- 700000L
  step <- 12L
  idx <- seq(1L, n, by = step)
  big_int1 <- rep_len(sample.int(100L, step, replace = TRUE), n)
  big_int1[idx] <- seq_along(idx)
  big_int2 <- rep_len(sample.int(100L, step, replace = TRUE), n)
  big_int2[idx] <- seq_along(idx) * 3L

  zran_obj <- list(
    head_val = c(10L, 20L, 30L),
    big_int1 = big_int1,
    mid_chr  = c("middle_a", "middle_b", "middle_c"),
    big_int2 = big_int2,
    tail_val = structure(42L, note = "past_two_spans")
  )
  saveRDS(zran_obj, file.path(data_dir, "zran_multi_gz.rds"), compress = "gzip")
}

# ---------------------------------------------------------------------------
# Section 6: bgzf (test_bgzf.rds, multi_bgzf.rds)
# ---------------------------------------------------------------------------
if (run_section("bgzf")) {
  cat("=== Section: bgzf ===\n")

  write_bgzf(
    read_uncompressed_bytes(file.path(data_dir, "test.rds")),
    file.path(data_dir, "test_bgzf.rds")
  )
  write_bgzf(
    read_uncompressed_bytes(file.path(data_dir, "zran_multi_gz.rds")),
    file.path(data_dir, "multi_bgzf.rds")
  )
}

# ---------------------------------------------------------------------------
# Section 7: bz2 (test_bz2.rds, multi_bz2.rds, rle_bz2.rds)
# ---------------------------------------------------------------------------
if (run_section("bz2")) {
  cat("=== Section: bz2 ===\n")

  # 7a. Single-block bzip2 copy of test.rds
  saveRDS(
    readRDS(file.path(data_dir, "test.rds")),
    file.path(data_dir, "test_bz2.rds"),
    compress = "bzip2"
  )

  # 7b. Multi-block bzip2 copy of zran_multi_gz.rds (~5.6 MB uncompressed)
  saveRDS(
    readRDS(file.path(data_dir, "zran_multi_gz.rds")),
    file.path(data_dir, "multi_bz2.rds"),
    compress = "bzip2"
  )

  # 7c. Highly repetitive vector whose RLE1-expanded single bzip2 block exceeds
  #     level * 100,000 bytes (exercises bz2_inflate_syn_block outbuf growth)
  rle_obj <- list(
    zeros = integer(1000000L),
    tail_val = 99L
  )
  saveRDS(rle_obj, file.path(data_dir, "rle_bz2.rds"), compress = "bzip2")
}

# ---------------------------------------------------------------------------
# Section 7b: xz (test_xz.rds, multi_xz.rds)
# ---------------------------------------------------------------------------
if (run_section("xz")) {
  cat("=== Section: xz ===\n")

  # Single-block xz copy of test.rds via base R saveRDS(..., compress = "xz")
  saveRDS(
    readRDS(file.path(data_dir, "test.rds")),
    file.path(data_dir, "test_xz.rds"),
    compress = "xz"
  )

  # Multi-block/multi-stream xz copy of zran_multi_gz.rds (~5.6 MB uncompressed,
  # 1 MiB per independent xz stream -> 6 seek checkpoints)
  raw_bytes <- read_uncompressed_bytes(file.path(data_dir, "zran_multi_gz.rds"))
  out_con <- file(file.path(data_dir, "multi_xz.rds"), open = "wb")
  on.exit(close(out_con), add = TRUE)
  tmp_xz <- tempfile(fileext = ".xz")
  on.exit(unlink(tmp_xz), add = TRUE)
  step <- 1024L * 1024L
  pos <- 1L
  n <- length(raw_bytes)
  while (pos <= n) {
    end <- min(pos + step - 1L, n)
    xcon <- xzfile(tmp_xz, open = "wb", compression = 6L)
    writeBin(raw_bytes[pos:end], xcon)
    close(xcon)
    writeBin(readBin(tmp_xz, what = "raw", n = file.info(tmp_xz)$size), out_con)
    pos <- end + 1L
  }
}

# ---------------------------------------------------------------------------
# Section 8: corrupt (corrupt/01..12*.rds derived from test.rds;
#                     13_bad_rdata_magic.RData is in `rdata`,
#                     14_unsupported_v1.rds is in `v2`)
# ---------------------------------------------------------------------------
if (run_section("corrupt")) {
  cat("=== Section: corrupt ===\n")

  base <- readBin(
    file.path(data_dir, "test.rds"),
    what = "raw",
    n = file.info(file.path(data_dir, "test.rds"))$size
  )

  patch_bytes <- function(raw_vec, idx, expected_hex, new_hex) {
    exp_raw <- as.raw(expected_hex)
    new_raw <- as.raw(new_hex)
    stopifnot(length(idx) == length(exp_raw), length(idx) == length(new_raw))
    if (!identical(raw_vec[idx], exp_raw)) {
      stop(
        "Unexpected pre-patch bytes at offset(s) ", paste(idx, collapse = ","),
        ": got ", paste(sprintf("%02x", as.integer(raw_vec[idx])), collapse = " "),
        ", expected ", paste(sprintf("%02x", as.integer(exp_raw)), collapse = " ")
      )
    }
    raw_vec[idx] <- new_raw
    raw_vec
  }

  write_corrupt <- function(fname, raw_vec) {
    writeBin(raw_vec, file.path(corrupt_dir, fname))
  }

  # 01: ASCII mode ('X' -> 'A')
  write_corrupt("01_bad_header_mode.rds", patch_bytes(base, 1L, 0x58, 0x41))
  # 02: missing newline after mode ('\n' -> ' ')
  write_corrupt("02_bad_header_nl.rds", patch_bytes(base, 2L, 0x0a, 0x20))
  # 03: truncated header (10 bytes)
  write_corrupt("03_trunc_header.rds", base[1:10])
  # 04: unknown SEXPTYPE (NILVALUE_SXP 0xfe -> 99)
  write_corrupt("04_unknown_sxp.rds", patch_bytes(base, 35L, 0xfe, 0x63))
  # 05: negative vector length (2 -> -5)
  write_corrupt("05_neg_vec_len.rds",
                patch_bytes(base, 56:59, c(0x00, 0x00, 0x00, 0x02), c(0xff, 0xff, 0xff, 0xfb)))
  # 06: truncated mid-vector (60 bytes)
  write_corrupt("06_trunc_mid_vec.rds", base[1:60])
  # 07: negative CHARSXP length (1 -> -5)
  write_corrupt("07_bad_char_len.rds",
                patch_bytes(base, 128:131, c(0x00, 0x00, 0x00, 0x01), c(0xff, 0xff, 0xff, 0xfb)))
  # 08: REFSXP with ref index 0 (0xfe -> 0xff, 0x0a -> 0x00)
  b08 <- patch_bytes(base, 35L, 0xfe, 0xff)
  b08 <- patch_bytes(b08, 39L, 0x0a, 0x00)
  write_corrupt("08_bad_ref_zero.rds", b08)
  # 09: truncated mid-attributes (850 bytes)
  write_corrupt("09_trunc_attribs.rds", base[1:850])
  # 10: negative bytecode nreps (1 -> -3)
  write_corrupt("10_bad_bc_nreps.rds",
                patch_bytes(base, 664:667, c(0x00, 0x00, 0x00, 0x01), c(0xff, 0xff, 0xff, 0xfd)))
  # 11: negative CHARSXP length in names attribute (3 -> -5)
  write_corrupt("11_bad_names_char_len.rds",
                patch_bytes(base, 830:833, c(0x00, 0x00, 0x00, 0x03), c(0xff, 0xff, 0xff, 0xfb)))
  # 12: truncated header (14 bytes)
  write_corrupt("12_trunc_header_14b.rds", base[1:14])
}

# ---------------------------------------------------------------------------
# Section 9: golden_rdsi (test.rds.rdsi, test.RData.rdsi,
#                         zran_multi_gz.rds.rdsi, multi_bgzf.rds.rdsi,
#                         multi_bz2.rds.rdsi)
# ---------------------------------------------------------------------------
if (run_section("golden_rdsi")) {
  cat("=== Section: golden_rdsi ===\n")

  if (!requireNamespace("indexrds", quietly = TRUE)) {
    stop("Package 'indexrds' must be installed to generate golden .rdsi files.")
  }
  fixtures <- c("test.rds", "test.RData", "zran_multi_gz.rds", "multi_bgzf.rds", "multi_bz2.rds", "multi_xz.rds")
  for (fx in fixtures) {
    fpath <- file.path(data_dir, fx)
    out_path <- paste0(fpath, ".rdsi")
    # Use 3 MiB zran_span for zran_multi_gz.rds -> 2 checkpoints (~65 KB) instead of 4 (~129 KB)
    zspan <- if (fx == "zran_multi_gz.rds") 3 * 1024 * 1024 else 1024 * 1024
    idx <- indexrds::indexRDS(fpath, zran_span = zspan)
    indexrds::rdsi_save_index(idx, out_path)
    cat(sprintf("Wrote %s (%d bytes)\n", out_path, file.info(out_path)$size))
  }
}

cat("Done.\n")
