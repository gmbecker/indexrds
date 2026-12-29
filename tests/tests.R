library(indexrds)

test_data_dir <- if (dir.exists("test_data")) "test_data" else "tests/test_data"

read_tsv <- function(fname) {
  read.table(file.path(test_data_dir, fname), header = TRUE, sep = "\t",
             quote = "", comment.char = "#", colClasses = "character",
             stringsAsFactors = FALSE)
}

load_orig <- function(fpath) {
  if (grepl("\\.rdata$", fpath, ignore.case = TRUE)) {
    e <- new.env(parent = emptyenv())
    load(fpath, envir = e)
    as.list(e, all.names = TRUE)
  } else {
    readRDS(fpath)
  }
}

compare_extracted <- function(got, exp_val, mode) {
  switch(mode,
    identical = identical(got, exp_val),
    env       = isTRUE(all.equal(got, exp_val, all.names = TRUE, tolerance = 0)),
    fn        = isTRUE(all.equal(got, exp_val, check.environment = FALSE, tolerance = 0)),
    FALSE
  )
}

try_ret_false <- function(expr) isTRUE(try(expr, silent = TRUE))

assert_err <- function(expr) {
  try_ret_false({ tools::assertError(expr); TRUE })
}

eval_expected <- function(orig, expr) {
  if (is.null(orig) || expr == "-") return(NULL)
  eval(parse(text = expr), envir = list2env(list(orig = orig), parent = baseenv()))
}

check_parse <- function(r) {
  if (r[["parse_ok"]] == "-") return(NA)
  exp_v <- if (r[["parse_ok"]] == "1") {
    c(steps = as.integer(r[["exp_steps"]]), preds = as.integer(r[["exp_preds"]]))
  } else {
    c(steps = NA_integer_, preds = NA_integer_)
  }
  identical(indexrds:::rdsipath_check_parse(r[["path"]]), exp_v)
}

check_lookup <- function(r, idx) {
  if (is.null(idx) || r[["access_ok"]] == "-") return(NA)
  path_str <- r[["path"]]
  if (r[["access_ok"]] == "0") return(assert_err(rdsi_path_exists(path_str, idx)))
  exp_n <- 0L
  if (r[["exp_elts"]] != "empty") {
    exp_n <- length(strsplit(r[["exp_elts"]], ",", fixed = TRUE)[[1L]])
  }
  try_ret_false(
    identical(rdsi_path_exists(path_str, idx), exp_n > 0L) &&
      length(rdsi_normalize_path(path_str, idx)) == exp_n
  )
}

check_extract <- function(r, idx, exp_val) {
  if (is.null(idx) || r[["r_expr"]] == "-") return(NA)
  try_ret_false({
    got <- rdsi_extract_objs(idx, r[["path"]])
    length(got) == 1L && compare_extracted(got[[1L]], exp_val, r[["cmp_mode"]])
  })
}

check_atomic <- function(r, idx, exp_val) {
  if (is.null(idx) || r[["atomic_start"]] == "-") return(NA)
  st <- as.integer(r[["atomic_start"]])
  nw <- as.integer(r[["atomic_n"]])
  try_ret_false({
    got <- rdsi_extract_slice(idx, r[["path"]], st, nw)
    length(got) == 1L && identical(got[[1L]], exp_val[seq.int(st, length.out = nw)])
  })
}

read_rdsi_masked <- function(path) {
  b <- readBin(path, "raw", file.info(path)$size)
  b[32L:39L] <- as.raw(0L) # mask 8-byte target_mtime header field
  b
}

## 1. Valid & corrupt/unsupported indexing (index_cases.tsv, error_cases.tsv)
idx_df <- read_tsv("index_cases.tsv")
idx_df$passed <- vapply(idx_df$file, function(f) {
  try_ret_false(is(indexRDS(file.path(test_data_dir, f)), "indexRDS"))
}, logical(1))

err_df <- read_tsv("error_cases.tsv")
err_df$passed <- mapply(function(f, code) {
  if (code == "stream_reject") {
    needle <- "Error opening file for indexing"
  } else {
    needle <- sprintf("(code %s)", code)
  }
  tryCatch({
    indexRDS(file.path(test_data_dir, f))
    FALSE
  }, error = function(e) grepl(needle, conditionMessage(e), fixed = TRUE))
}, err_df$file, err_df$code, USE.NAMES = FALSE)

## 2. Unified RDSIPath table: parse, lookup, extract, atomic slice (rdsipath_cases.tsv)
one_row_test <- function(r, idx, orig) {
  exp_val <- eval_expected(orig, r[["r_expr"]])
  c(parse_ok          = check_parse(r),
    lookup_ok         = check_lookup(r, idx),
    extract_ok        = check_extract(r, idx, exp_val),
    extract_atomic_ok = check_atomic(r, idx, exp_val))
}

path_df <- read_tsv("rdsipath_cases.tsv")
path_blocks <- split(path_df, factor(path_df$fixture, levels = unique(path_df$fixture)))
path_res <- do.call(rbind, lapply(path_blocks, function(sub_df) {
  fx <- sub_df$fixture[1L]
  if (fx == "-") {
    idx <- NULL
    orig <- NULL
  } else {
    fpath <- file.path(test_data_dir, fx)
    idx <- indexRDS(fpath)
    orig <- if (any(sub_df$r_expr != "-")) load_orig(fpath) else NULL
  }
  mat <- t(apply(sub_df, 1L, one_row_test, idx = idx, orig = orig))
  cbind(sub_df[, c("fixture", "label", "path")], as.data.frame(mat))
}))

## 3. rdsi_all_elt_paths round-trip, max_depth, and duplicate/unquotable names
rt_fx <- c("test.rds", "grow_test.rds", "dup_names.rds", "test.RData", "test_v2.rds")
rt_ok <- vapply(rt_fx, function(fx) {
  idx <- indexRDS(file.path(test_data_dir, fx))
  all_p <- rdsi_all_elt_paths(idx)
  identical(all_p[1L], "/") && all(vapply(all_p, rdsi_path_exists, logical(1), index = idx))
}, logical(1))

dup_idx <- indexRDS(file.path(test_data_dir, "dup_names.rds"))
dup_ok <- c(
  max_depth_0 = identical(rdsi_all_elt_paths(dup_idx, max_depth = 0), "/"),
  max_depth_1 = length(rdsi_all_elt_paths(dup_idx, max_depth = 1)) == 12L
)

## 4. inspectRDS golden output (str_cases.tsv), file-path & str() dispatch, staleness
norm_hdr <- function(x) {
  x[1L] <- sub("^RDSI for (?:tests/)?test_data/", "RDSI for test_data/", x[1L])
  x
}
str_df <- read_tsv("str_cases.tsv")
str_df$passed <- mapply(function(fixture, rdsipath, max_depth, max_kids, expected_file) {
  fpath <- file.path(test_data_dir, fixture)
  idx <- indexRDS(fpath)
  rp <- NULL
  if (rdsipath != "-") rp <- rdsipath
  got <- norm_hdr(capture.output(inspectRDS(idx, max_depth = max_depth,
                                            max_kids = max_kids, rdsipath = rp)))
  got_file <- norm_hdr(capture.output(inspectRDS(fpath, max_depth = max_depth,
                                                 max_kids = max_kids, rdsipath = rp)))
  got_str <- norm_hdr(capture.output(str(idx, max_depth = max_depth,
                                         max_kids = max_kids, rdsipath = rp)))
  exp_l <- norm_hdr(readLines(file.path(test_data_dir, expected_file), warn = FALSE))
  identical(got, exp_l) && identical(got_file, exp_l) && identical(got_str, exp_l)
}, str_df$fixture, str_df$rdsipath, as.integer(str_df$max_depth),
   as.integer(str_df$max_kids), str_df$expected_file, USE.NAMES = FALSE)

## 5. .rdsi persistence round-trip, staleness & golden format stability
persist_fx <- c("test.rds", "zran_multi_gz.rds", "multi_bgzf.rds", "multi_bz2.rds", "multi_xz.rds", "test.RData")
persist_mat <- t(vapply(persist_fx, function(fx) {
  fpath <- file.path(test_data_dir, fx)
  tmp1 <- tempfile(fileext = ".rdsi")
  tmp2 <- tempfile(fileext = ".rdsi")
  on.exit(unlink(c(tmp1, tmp2)), add = TRUE)

  zspan <- if (fx == "zran_multi_gz.rds") 3 * 1024 * 1024 else 1024 * 1024
  fresh_idx <- indexRDS(fpath, zran_span = zspan)
  rdsi_save_index(fresh_idx, tmp1)
  reloaded <- rdsi_load_index(file = fpath, index_file = tmp1)
  rdsi_save_index(reloaded, tmp2)

  rt_ok <- identical(readBin(tmp1, "raw", file.info(tmp1)$size),
                     readBin(tmp2, "raw", file.info(tmp2)$size))

  golden_ok <- NA
  if (.Platform$endian == "little") {
    golden <- paste0(fpath, ".rdsi")
    golden_ok <- try_ret_false(
      is(rdsi_load_index(file = fpath, index_file = golden), "indexRDS") &&
        identical(read_rdsi_masked(golden), read_rdsi_masked(tmp1))
    )
  }
  c(roundtrip = rt_ok, golden = golden_ok)
}, logical(2)))

stale_ok <- logical(0)
if (.Platform$endian == "little") {
  # Staleness regression: pair test.rds.rdsi (1015 B) with same-size different-CRC
  # corrupt/01_bad_header_mode.rds (1015 B) and different-size grow_test.rds (5626 B)
  gold_rdsi <- file.path(test_data_dir, "test.rds.rdsi")
  stale_fp_idx <- rdsi_load_index(file = file.path(test_data_dir, "corrupt/01_bad_header_mode.rds"),
                                  index_file = gold_rdsi, check_freshness = FALSE)
  stale_sz_idx <- rdsi_load_index(file = file.path(test_data_dir, "grow_test.rds"),
                                  index_file = gold_rdsi, check_freshness = FALSE)
  stale_str <- capture.output(inspectRDS(stale_fp_idx))
  stale_ok <- c(
    fprint_load_err = assert_err(rdsi_load_index(file = file.path(test_data_dir, "corrupt/01_bad_header_mode.rds"),
                                                 index_file = gold_rdsi)),
    fprint_false    = isFALSE(rdsi_check_freshness(stale_fp_idx, error = FALSE)),
    fprint_err      = assert_err(rdsi_check_freshness(stale_fp_idx, error = TRUE)),
    fprint_str      = length(stale_str) == 2L && any(grepl("stale|fingerprint|modified", stale_str, ignore.case = TRUE)),
    size_false      = isFALSE(rdsi_check_freshness(stale_sz_idx, error = FALSE)),
    size_err        = assert_err(rdsi_check_freshness(stale_sz_idx, error = TRUE))
  )
}

## 6. Multi-element CPLXSXP, RAWSXP, STRSXP & VECSXP slicing (raw, gzip, bzip2)
shared_env <- new.env(hash = FALSE, parent = baseenv())
shared_env$k <- 42L
fn_a <- function(x) x + 1L
fn_b <- function(x) x + 2L
environment(fn_a) <- shared_env
environment(fn_b) <- shared_env

slice_obj <- list(
  cplx = c(1 + 2i, -3.5 + 0.25i, NA_complex_, 0 - 7.125i, 42 + 99.5i, -0.5 - 0.5i),
  raw  = as.raw(0:255),
  chr  = c("alpha", "", NA_character_, "caf\u00e9", "omega", "tail_str"),
  lst  = list(1:3, list(a = "x", b = 2.5), shared_env, fn_a, fn_b, NULL),
  nil  = NULL
)
slice_modes <- c(raw = "none", gz = "gzip", bgzf = "bgzf", bz2 = "bzip2", xz = "xz")
slice_extra_mat <- t(vapply(names(slice_modes), function(m) {
  tf <- tempfile(fileext = ".rds")
  on.exit(unlink(tf), add = TRUE)
  comp <- slice_modes[[m]]
  if (comp == "none") {
    saveRDS(slice_obj, tf, compress = FALSE)
  } else if (comp == "bgzf") {
    saveRDS_bgzf(slice_obj, tf)
  } else {
    saveRDS(slice_obj, tf, compress = comp)
  }
  idx <- indexRDS(tf)
  lst_ref_slice <- rdsi_extract_slice(idx, "/lst", 3, 3)[[1L]]
  mixed_slice <- rdsi_extract_slice(idx, "/(cplx|raw|chr|lst)", 2, 2)
  c(
    cplx_mid  = identical(rdsi_extract_slice(idx, "/cplx", 2, 4)[[1L]], slice_obj$cplx[2:5]),
    cplx_tail = identical(rdsi_extract_slice(idx, "/cplx", 5, 2)[[1L]], slice_obj$cplx[5:6]),
    cplx_oob  = assert_err(rdsi_extract_slice(idx, "/cplx", 5, 3)),
    raw_head  = identical(rdsi_extract_slice(idx, "/raw", 1, 16)[[1L]], slice_obj$raw[1:16]),
    raw_mid   = identical(rdsi_extract_slice(idx, "/raw", 100, 50)[[1L]], slice_obj$raw[100:149]),
    raw_tail  = identical(rdsi_extract_slice(idx, "/raw", 250, 7)[[1L]], slice_obj$raw[250:256]),
    raw_oob   = assert_err(rdsi_extract_slice(idx, "/raw", 250, 8)),
    chr_head  = identical(rdsi_extract_slice(idx, "/chr", 1, 3)[[1L]], slice_obj$chr[1:3]),
    chr_mid   = identical(rdsi_extract_slice(idx, "/chr", 2, 4)[[1L]], slice_obj$chr[2:5]),
    chr_tail  = identical(rdsi_extract_slice(idx, "/chr", 5, 2)[[1L]], slice_obj$chr[5:6]),
    chr_enc   = identical(Encoding(rdsi_extract_slice(idx, "/chr", 4, 1)[[1L]]), "UTF-8"),
    chr_oob   = assert_err(rdsi_extract_slice(idx, "/chr", 5, 3)),
    lst_head  = identical(rdsi_extract_slice(idx, "/lst", 1, 2)[[1L]], unname(slice_obj$lst[1:2])),
    lst_refs  = identical(length(lst_ref_slice), 3L) &&
                identical(environment(lst_ref_slice[[2L]]), lst_ref_slice[[1L]]) &&
                identical(environment(lst_ref_slice[[3L]]), lst_ref_slice[[1L]]) &&
                identical(lst_ref_slice[[1L]]$k, 42L),
    lst_tail  = identical(rdsi_extract_slice(idx, "/lst", 6, 1)[[1L]], list(NULL)),
    lst_oob   = assert_err(rdsi_extract_slice(idx, "/lst", 6, 2)),
    mixed_ok  = length(mixed_slice) == 4L &&
                identical(mixed_slice[[1L]], slice_obj$cplx[2:3]) &&
                identical(mixed_slice[[2L]], slice_obj$raw[2:3]) &&
                identical(mixed_slice[[3L]], slice_obj$chr[2:3]) &&
                identical(mixed_slice[[4L]][[1L]], slice_obj$lst[[2L]]),
    nil_err   = assert_err(rdsi_extract_slice(idx, "/nil", 1, 1))
  )
}, logical(18)))

## 7. Streaming writers (saveRDS_bgzf, saveRDS_blockxz) and rdsi_recompress
check_codec_magic <- function(fpath, codec) {
  switch(codec,
    bgzf    = identical(readBin(fpath, "raw", n = 14L)[c(1L, 2L, 13L, 14L)],
                        as.raw(c(0x1f, 0x8b, 0x42, 0x43))),
    blockxz = identical(readBin(fpath, "raw", n = 6L),
                        as.raw(c(0xfd, 0x37, 0x7a, 0x58, 0x5a, 0x00))),
    FALSE
  )
}

check_file_battery <- function(fpath, orig, codec = NULL, cmp = "identical",
                               ref_idx = NULL, slice = NULL) {
  idx <- indexRDS(fpath)
  f_rdsi <- tempfile(fileext = ".rdsi")
  on.exit(unlink(f_rdsi), add = TRUE)
  rdsi_save_index(idx, f_rdsi)
  idx_rt <- rdsi_load_index(fpath, f_rdsi)

  nms <- names(orig)
  edge_nms <- c(nms[[1L]], nms[[length(nms)]])
  edge_paths <- paste0("/", edge_nms)

  magic_ok <- NA
  if (!is.null(codec)) {
    magic_ok <- check_codec_magic(fpath, codec)
  }

  idx_paths <- rdsi_all_elt_paths(idx)
  str_body <- capture.output(inspectRDS(idx))[-1L]
  paths_ok <- all(vapply(paste0("/", nms), rdsi_path_exists, logical(1), index = idx))
  str_ok <- all(vapply(edge_nms, function(nm) any(grepl(nm, str_body, fixed = TRUE)), logical(1)))
  if (!is.null(ref_idx)) {
    paths_ok <- identical(idx_paths, rdsi_all_elt_paths(ref_idx))
    str_ok <- identical(str_body, capture.output(inspectRDS(ref_idx))[-1L])
  }

  ext_ok <- all(mapply(function(p, nm) {
    compare_extracted(rdsi_extract_objs(idx, p)[[1L]], orig[[nm]], cmp)
  }, edge_paths, edge_nms, USE.NAMES = FALSE))

  slice_ok <- NA
  if (!is.null(slice)) {
    slice_ok <- identical(rdsi_extract_slice(idx, slice$path, slice$start, slice$n)[[1L]], slice$exp) &&
                identical(rdsi_extract_slice(idx_rt, slice$path, slice$start, slice$n)[[1L]], slice$exp)
  }

  rdsi_rt_ok <- isTRUE(rdsi_check_freshness(idx_rt, error = FALSE)) &&
                identical(rdsi_all_elt_paths(idx_rt), idx_paths) &&
                identical(capture.output(inspectRDS(idx_rt))[-1L], str_body) &&
                compare_extracted(rdsi_extract_objs(idx_rt, edge_paths[[2L]])[[1L]],
                                  orig[[edge_nms[[2L]]]], cmp)

  c(
    reload  = compare_extracted(load_orig(fpath), orig, cmp),
    magic   = magic_ok,
    paths   = paths_ok,
    str     = str_ok,
    extract = ext_ok,
    slice   = slice_ok,
    rdsi_rt = rdsi_rt_ok
  )
}

big_obj <- list(
  head = "start",
  vals = seq_len(50000L) * 1.5, # ~400 KB -> spans multiple 64 KB blocks
  tail = list(flag = TRUE, label = "caf\u00e9")
)
big_slice <- list(path = "/vals", start = 25000L, n = 100L, exp = big_obj$vals[25000:25099])

writer_res <- local({
  specs <- list(
    bgzf_def    = list(fn = saveRDS_bgzf,    args = list(),                                   codec = "bgzf"),
    bgzf_v2     = list(fn = saveRDS_bgzf,    args = list(version = 2L),                       codec = "bgzf"),
    bgzf_c0     = list(fn = saveRDS_bgzf,    args = list(compression = 0L),                   codec = "bgzf"),
    bgzf_c9     = list(fn = saveRDS_bgzf,    args = list(compression = 9L),                   codec = "bgzf"),
    blockxz_def = list(fn = saveRDS_blockxz, args = list(block_size = 65536),                 codec = "blockxz"),
    blockxz_v2  = list(fn = saveRDS_blockxz, args = list(block_size = 65536, version = 2L),   codec = "blockxz"),
    blockxz_c0  = list(fn = saveRDS_blockxz, args = list(block_size = 65536, compression = 0L), codec = "blockxz"),
    blockxz_c9  = list(fn = saveRDS_blockxz, args = list(block_size = 65536, compression = 9L), codec = "blockxz")
  )
  out_files <- vapply(names(specs), function(nm) tempfile(fileext = ".rds"), character(1))
  on.exit(unlink(out_files), add = TRUE)

  mat <- t(vapply(names(specs), function(nm) {
    s <- specs[[nm]]
    f <- out_files[[nm]]
    do.call(s$fn, c(list(big_obj, f), s$args))
    check_file_battery(f, big_obj, codec = s$codec, slice = big_slice)
  }, logical(7)))

  extra <- c(
    bgzf_c0_gt_c9    = file.info(out_files[["bgzf_c0"]])$size > file.info(out_files[["bgzf_c9"]])$size,
    blockxz_c0_gt_c9 = file.info(out_files[["blockxz_c0"]])$size > file.info(out_files[["blockxz_c9"]])$size,
    bgzf_bad_file    = assert_err(saveRDS_bgzf(1L, "")),
    bgzf_bad_ver     = assert_err(saveRDS_bgzf(1L, out_files[["bgzf_def"]], version = 1L)),
    bgzf_bad_comp_hi = assert_err(saveRDS_bgzf(1L, out_files[["bgzf_def"]], compression = 10L)),
    bgzf_bad_comp_lo = assert_err(saveRDS_bgzf(1L, out_files[["bgzf_def"]], compression = -1L)),
    bgzf_bad_dir     = assert_err(saveRDS_bgzf(1L, "/nonexistent_dir_rdsi_bgzf/out.rds")),
    bxz_bad_file     = assert_err(saveRDS_blockxz(1L, "")),
    bxz_bad_bsz      = assert_err(saveRDS_blockxz(1L, out_files[["blockxz_def"]], block_size = 0)),
    bxz_bad_ver      = assert_err(saveRDS_blockxz(1L, out_files[["blockxz_def"]], version = 1L)),
    bxz_bad_comp_hi  = assert_err(saveRDS_blockxz(1L, out_files[["blockxz_def"]], compression = 10L)),
    bxz_bad_comp_lo  = assert_err(saveRDS_blockxz(1L, out_files[["blockxz_def"]], compression = -1L)),
    bxz_bad_dir      = assert_err(saveRDS_blockxz(1L, "/nonexistent_dir_rdsi_bxz/out.rds"))
  )
  list(mat = mat, extra = extra)
})

recomp_res <- local({
  f_xz1 <- tempfile(fileext = ".rds")
  f_trunc_gz <- tempfile(fileext = ".rds")
  f_err_out <- tempfile(fileext = ".rds")
  saveRDS(big_obj, f_xz1, compress = "xz")
  src_gz <- file.path(test_data_dir, "zran_multi_gz.rds")
  writeBin(readBin(src_gz, "raw", n = 20L), f_trunc_gz)

  specs <- list(
    xz_auto   = list(src = f_xz1,                                     fmt = "auto",    codec = "blockxz", cmp = "identical", slice = big_slice, ext = ".rds"),
    gz_auto   = list(src = src_gz,                                    fmt = "auto",    codec = "bgzf",    cmp = "identical", slice = NULL,      ext = ".rds"),
    gz_bxz    = list(src = src_gz,                                    fmt = "blockxz", codec = "blockxz", cmp = "identical", slice = NULL,      ext = ".rds"),
    bgzf_bxz  = list(src = file.path(test_data_dir, "test_bgzf.rds"), fmt = "blockxz", codec = "blockxz", cmp = "env",       slice = NULL,      ext = ".rds"),
    bz_bgzf   = list(src = file.path(test_data_dir, "test_bz2.rds"),  fmt = "bgzf",    codec = "bgzf",    cmp = "env",       slice = NULL,      ext = ".rds"),
    bz_bxz    = list(src = file.path(test_data_dir, "test_bz2.rds"),  fmt = "blockxz", codec = "blockxz", cmp = "env",       slice = NULL,      ext = ".rds"),
    raw_bgzf  = list(src = file.path(test_data_dir, "test.rds"),      fmt = "bgzf",    codec = "bgzf",    cmp = "env",       slice = NULL,      ext = ".rds"),
    raw_bxz   = list(src = file.path(test_data_dir, "test.rds"),      fmt = "blockxz", codec = "blockxz", cmp = "env",       slice = NULL,      ext = ".rds"),
    rd_bgzf   = list(src = file.path(test_data_dir, "test.RData"),    fmt = "bgzf",    codec = "bgzf",    cmp = "identical", slice = NULL,      ext = ".RData"),
    rd_bxz    = list(src = file.path(test_data_dir, "test.RData"),    fmt = "blockxz", codec = "blockxz", cmp = "identical", slice = NULL,      ext = ".RData")
  )
  out_files <- vapply(specs, function(s) tempfile(fileext = s$ext), character(1))
  on.exit(unlink(c(f_xz1, f_trunc_gz, f_err_out, out_files)), add = TRUE)

  mat <- t(vapply(names(specs), function(nm) {
    s <- specs[[nm]]
    out <- out_files[[nm]]
    ret <- rdsi_recompress(s$src, out, format = s$fmt, block_size = 65536)
    c(
      ret_path = identical(ret, out),
      check_file_battery(out, load_orig(s$src), codec = s$codec,
                         cmp = s$cmp, ref_idx = indexRDS(s$src),
                         slice = s$slice)
    )
  }, logical(8)))

  errs <- c(
    err_missing   = assert_err(rdsi_recompress("/nonexistent_rdsi_in.rds", f_err_out)),
    err_same_path = assert_err(rdsi_recompress(f_xz1, f_xz1)),
    err_trunc_gz  = assert_err(rdsi_recompress(f_trunc_gz, f_err_out)),
    err_bad_fmt   = assert_err(rdsi_recompress(src_gz, f_err_out, format = "lz4")),
    err_bad_bsz   = assert_err(rdsi_recompress(src_gz, f_err_out, format = "blockxz", block_size = 0)),
    err_bad_comp  = assert_err(rdsi_recompress(src_gz, f_err_out, compression = 10L)),
    err_bad_dir   = assert_err(rdsi_recompress(src_gz, "/nonexistent_dir_rdsi_recomp/out.rds"))
  )
  list(mat = mat, errs = errs)
})

## Tabulate & report
path_cols <- c("parse_ok", "lookup_ok", "extract_ok", "extract_atomic_ok")
all_checks <- c(idx_df$passed, err_df$passed, unlist(path_res[, path_cols]),
                rt_ok, dup_ok, str_df$passed, stale_ok, persist_mat,
                slice_extra_mat, writer_res$mat, writer_res$extra,
                recomp_res$mat, recomp_res$errs)
n_pass <- sum(all_checks, na.rm = TRUE)
n_fail <- sum(!all_checks, na.rm = TRUE)

cat(sprintf("\nRDSIPath matrix: %s\n",
            paste(sprintf("%s=%d/%d", path_cols,
                          colSums(path_res[, path_cols], na.rm = TRUE),
                          colSums(!is.na(path_res[, path_cols]))),
                  collapse = ", ")))
cat(sprintf("R test suite summary: %d passed, %d failed (total %d)\n",
            n_pass, n_fail, n_pass + n_fail))

if (n_fail > 0L) {
  bad_rows <- path_res[rowSums(!path_res[, path_cols], na.rm = TRUE) > 0L, , drop = FALSE]
  if (nrow(bad_rows) > 0L) print(bad_rows)
  for (df in list(idx_df, err_df, str_df)) {
    if (any(!df$passed)) print(df[!df$passed, , drop = FALSE])
  }
  checks <- list(all_paths = rt_ok, max_depth = dup_ok, staleness = stale_ok,
                 persist = persist_mat, slice_extra = slice_extra_mat,
                 writer_mat = writer_res$mat, writer_extra = writer_res$extra,
                 recomp_mat = recomp_res$mat, recomp_errs = recomp_res$errs)
  for (nm in names(checks)) {
    if (any(!checks[[nm]], na.rm = TRUE)) {
      cat(nm, ":\n")
      print(checks[[nm]])
    }
  }
  stop(sprintf("%d R test(s) failed.", n_fail))
}
