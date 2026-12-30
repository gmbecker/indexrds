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

## 8. Expanded rdsi_extract_slice (keep_attrs, factor, POSIXlt, ALTREP) & rdsi_extract_df_slice
slice_api_res <- local({
  f_main <- tempfile(fileext = ".rds")
  f_root_df <- tempfile(fileext = ".rds")
  f_root_plt <- tempfile(fileext = ".rds")
  f_bgzf_df <- tempfile(fileext = ".rds")
  f_rdsi <- paste0(f_main, ".rdsi")
  on.exit(unlink(c(f_main, f_root_df, f_root_plt, f_bgzf_df, f_rdsi)), add = TRUE)

  named_num <- structure(
    c(10.5, 20.5, 30.5, 40.5, 50.5, 60.5),
    names = paste0("n", 1:6),
    label = "weights",
    custom = "drop_in_auto"
  )
  fac <- structure(
    factor(c("lo", "hi", "mid", "lo", "hi", "mid"), levels = c("lo", "mid", "hi")),
    names = paste0("f", 1:6),
    extra = 123L
  )
  ord_fac <- structure(
    ordered(c("s", "m", "l", "m", "s", "l"), levels = c("s", "m", "l")),
    label = "size_ord",
    extra = "drop_me"
  )
  dt <- as.Date("2025-01-01") + 0:5
  pt <- structure(
    as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:5) * 3600,
    custom = "pt_meta"
  )
  plt_utc <- structure(
    as.POSIXlt(as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:5) * 3661, tz = "UTC"),
    custom = "plt_meta"
  )
  plt_ny <- as.POSIXlt(
    c("2025-01-01 00:00:00", "2025-04-02 01:02:03", "2025-07-03 04:05:06",
      "2025-10-04 07:08:09", "2025-11-15 10:11:12", "2025-12-20 13:14:15"),
    tz = "America/New_York"
  )
  plt_named <- as.POSIXlt(
    as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:5) * 60,
    tz = "UTC"
  )
  names(plt_named) <- paste0("t", 1:6)

  named_chr <- structure(
    c("a", "b", NA_character_, "caf\u00e9", "e", "f"),
    names = paste0("s", 1:6),
    label = "strings",
    "bob's_tag" = "quoted_attr",
    "has space" = "spaced_attr",
    "a/b" = "slash_attr"
  )
  named_lst <- structure(
    list(x1 = 1L, x2 = "two", x3 = 3.5, x4 = NULL, x5 = TRUE),
    class = "my_list",
    custom = "lst_meta"
  )
  alt_str_named <- setNames(as.character(1:20), paste0("k", 1:20))
  attr(alt_str_named, "label") <- "seq_lbl"
  attr(alt_str_named, "custom") <- 99L

  base_df <- data.frame(
    idx_col = 1:10,
    def_str = as.character(1:10),
    num_col = seq(1.5, 15.0, by = 1.5),
    lgl_col = rep(c(TRUE, FALSE), 5L),
    chr_col = c("a", "b", NA_character_, "caf\u00e9", letters[5:10]),
    fac_col = factor(rep(c("lo", "hi"), 5L)),
    ord_col = ordered(rep(c("s", "m"), 5L), levels = c("s", "m")),
    dt_col  = as.Date("2025-06-01") + 0:9,
    stringsAsFactors = FALSE
  )
  base_df$plt_col <- as.POSIXlt(
    as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:9) * 3661,
    tz = "UTC"
  )
  base_df$lst_col <- lapply(1:10, function(i) seq_len(i %% 3L + 1L))

  df_chr <- base_df
  rownames(df_chr) <- paste0("row_", 1:10)
  df_int <- base_df
  attr(df_int, "row.names") <- seq(10L, 100L, by = 10L)
  df_alt <- base_df
  attr(df_alt, "row.names") <- 1:10
  df_two <- data.frame(a = c(1L, 2L), b = c("x", "y"), stringsAsFactors = FALSE)
  attr(df_two, "row.names") <- c(10L, 20L)

  df_attrs <- base_df
  attr(df_attrs, "label") <- "df_lbl"
  attr(df_attrs, "df_meta") <- "always_kept"
  attr(df_attrs$num_col, "label") <- "col_lbl"
  attr(df_attrs$num_col, "col_meta") <- 42L

  obj <- list(
    named_num     = named_num,
    fac           = fac,
    ord_fac       = ord_fac,
    dt            = dt,
    pt            = pt,
    plt_utc       = plt_utc,
    plt_ny        = plt_ny,
    plt_named     = plt_named,
    named_chr     = named_chr,
    named_lst     = named_lst,
    alt_int       = 1:2000,
    alt_desc      = 2000:1,
    alt_real      = as.numeric(1:2000),
    alt_big_real  = seq.int(1, 2^31 + 10),
    alt_str_int   = as.character(1:1000),
    alt_str_dbl   = as.character(seq(1.5, 20.5, by = 1)),
    alt_wrap_int  = sort(c(5L, 2L, 8L, 1L, 4L, 3L)),
    alt_wrap_real = sort(c(5.5, 2.5, 8.5, 1.5, 4.5, 3.5)),
    alt_str_named = alt_str_named,
    df_auto       = base_df,
    df_chr        = df_chr,
    df_int        = df_int,
    df_alt        = df_alt,
    df_two        = df_two,
    df_attrs      = df_attrs
  )
  saveRDS(obj, f_main, compress = FALSE)
  saveRDS(base_df, f_root_df, compress = FALSE)
  saveRDS(plt_ny, f_root_plt, compress = FALSE)
  saveRDS_bgzf(base_df, f_bgzf_df)

  idx <- indexRDS(f_main)
  rdsi_save_index(idx, f_rdsi)

  strip_attrs <- function(x) { attributes(x) <- NULL; x }

  ## Parameterized keep_attrs cases for rdsi_extract_slice
  ka_cases <- list(
    num = list(
      path = "/named_num", start = 2L, n = 3L,
      auto = structure(named_num[2:4], label = "weights"),
      all  = structure(named_num[2:4], label = "weights", custom = "drop_in_auto"),
      none = unname(as.numeric(named_num[2:4]))
    ),
    fac = list(
      path = "/fac", start = 2L, n = 4L,
      auto = structure(fac[2:5], extra = NULL),
      all  = structure(fac[2:5], extra = 123L),
      none = as.integer(fac[2:5])
    ),
    ord_fac = list(
      path = "/ord_fac", start = 2L, n = 4L,
      auto = structure(ord_fac[2:5], label = "size_ord"),
      all  = structure(ord_fac[2:5], label = "size_ord", extra = "drop_me"),
      none = as.integer(ord_fac[2:5])
    ),
    dt = list(
      path = "/dt", start = 3L, n = 3L,
      auto = dt[3:5],
      all  = dt[3:5],
      none = as.numeric(dt[3:5])
    ),
    pt = list(
      path = "/pt", start = 2L, n = 3L,
      auto = structure(pt[2:4], custom = NULL),
      all  = structure(pt[2:4], custom = "pt_meta"),
      none = as.numeric(pt[2:4])
    ),
    plt_utc = list(
      path = "/plt_utc", start = 2L, n = 3L,
      auto = structure(plt_utc[2:4], custom = NULL),
      all  = structure(plt_utc[2:4], custom = "plt_meta"),
      none = strip_attrs(plt_utc[2:4])
    ),
    plt_ny = list(
      path = "/plt_ny", start = 2L, n = 4L,
      auto = plt_ny[2:5],
      all  = plt_ny[2:5],
      none = strip_attrs(plt_ny[2:5])
    ),
    plt_named = list(
      path = "/plt_named", start = 2L, n = 3L,
      auto = plt_named[2:4],
      all  = plt_named[2:4],
      none = lapply(strip_attrs(plt_named[2:4]), unname)
    ),
    chr = list(
      path = "/named_chr", start = 3L, n = 3L,
      auto = structure(named_chr[3:5], label = "strings"),
      all  = structure(named_chr[3:5], label = "strings",
                       "bob's_tag" = "quoted_attr",
                       "has space" = "spaced_attr",
                       "a/b" = "slash_attr"),
      none = unname(as.character(named_chr[3:5]))
    ),
    lst = list(
      path = "/named_lst", start = 2L, n = 3L,
      auto = structure(unclass(named_lst)[2:4], class = "my_list"),
      all  = structure(unclass(named_lst)[2:4], class = "my_list", custom = "lst_meta"),
      none = unname(unclass(named_lst)[2:4])
    ),
    alt_str_named = list(
      path = "/alt_str_named", start = 5L, n = 4L,
      auto = structure(setNames(as.character(5:8), paste0("k", 5:8)), label = "seq_lbl"),
      all  = structure(setNames(as.character(5:8), paste0("k", 5:8)), label = "seq_lbl", custom = 99L),
      none = as.character(5:8)
    )
  )

  ka_mat <- t(vapply(names(ka_cases), function(nm) {
    cs <- ka_cases[[nm]]
    c(
      auto = identical(rdsi_extract_slice(idx, cs$path, cs$start, cs$n, keep_attrs = "auto")[[1L]], cs$auto),
      all  = identical(rdsi_extract_slice(idx, cs$path, cs$start, cs$n, keep_attrs = "all")[[1L]],  cs$all),
      none = identical(rdsi_extract_slice(idx, cs$path, cs$start, cs$n, keep_attrs = "none")[[1L]], cs$none)
    )
  }, logical(3)))

  ## Parameterized battery across all built-in serializable ALTREP classes
  altrep_cases <- list(
    compact_int_sm  = list(path = "/alt_int",       start = 5,    n = 6,    exp = 5:10),
    compact_int_big = list(path = "/alt_int",       start = 100,  n = 1200, exp = 100:1299),
    compact_desc    = list(path = "/alt_desc",      start = 10,   n = 600,  exp = (2000:1)[10:609]),
    compact_real    = list(path = "/alt_real",      start = 100,  n = 1200, exp = as.numeric(100:1299)),
    compact_bigreal = list(path = "/alt_big_real",  start = 2^31, n = 5,    exp = as.numeric(2^31 + 0:4)),
    def_str_int     = list(path = "/alt_str_int",   start = 500,  n = 10,   exp = as.character(500:509)),
    def_str_dbl     = list(path = "/alt_str_dbl",   start = 3,    n = 5,    exp = as.character(seq(3.5, 7.5, by = 1))),
    wrap_int        = list(path = "/alt_wrap_int",  start = 2,    n = 4,    exp = c(2L, 3L, 4L, 5L)),
    wrap_real       = list(path = "/alt_wrap_real", start = 2,    n = 4,    exp = c(2.5, 3.5, 4.5, 5.5)),
    attr_altrep     = list(path = "/alt_str_named", start = 5,    n = 4,    exp = ka_cases$alt_str_named$auto)
  )

  altrep_mat <- t(vapply(names(altrep_cases), function(nm) {
    cs <- altrep_cases[[nm]]
    c(
      is_altrep = rdsi_path_exists(paste0(cs$path, "[@@type = 'ALTREP_SXP']"), idx),
      slice_ok  = identical(rdsi_extract_slice(idx, cs$path, cs$start, cs$n)[[1L]], cs$exp)
    )
  }, logical(2)))

  ## Multi-match (including mixed POSIXlt + non-POSIXlt), zero-match, root POSIXlt, file/rdsi dispatch & errors
  multi_auto <- rdsi_extract_slice(idx, "/(named_num|fac|plt_ny)", 2L, 3L, keep_attrs = "auto")
  multi_none <- rdsi_extract_slice(idx, "/(named_num|fac|plt_ny)", 2L, 3L, keep_attrs = "none")
  slice_misc <- c(
    multi_auto     = length(multi_auto) == 3L &&
                     identical(multi_auto[[1L]], ka_cases$num$auto) &&
                     identical(multi_auto[[2L]], structure(fac[2:4], extra = NULL)) &&
                     identical(multi_auto[[3L]], plt_ny[2:4]),
    multi_none     = length(multi_none) == 3L &&
                     identical(multi_none[[1L]], ka_cases$num$none) &&
                     identical(multi_none[[2L]], as.integer(fac[2:4])) &&
                     identical(multi_none[[3L]], strip_attrs(plt_ny[2:4])),
    root_plt       = identical(rdsi_extract_slice(f_root_plt, "/", 2L, 3L)[[1L]], plt_ny[2:4]),
    zero_auto      = identical(rdsi_extract_slice(idx, "/no_such_elt", 1L, 2L, keep_attrs = "auto"), list()),
    zero_none      = identical(rdsi_extract_slice(idx, "/no_such_elt", 1L, 2L, keep_attrs = "none"), list()),
    via_rds_path   = identical(rdsi_extract_slice(f_main, "/named_num", 2L, 3L)[[1L]], ka_cases$num$auto),
    via_rdsi_path  = identical(rdsi_extract_slice(f_rdsi, "/named_num", 2L, 3L)[[1L]], ka_cases$num$auto),
    alt_oob_end    = assert_err(rdsi_extract_slice(idx, "/alt_int", 1995L, 10L)),
    alt_oob_start  = assert_err(rdsi_extract_slice(idx, "/alt_int", 2001L, 1L)),
    bad_keep_attrs = assert_err(rdsi_extract_slice(idx, "/named_num", 1L, 2L, keep_attrs = "invalid"))
  )

  ## Parameterized rdsi_extract_df_slice battery across row.names & containers
  df_cases <- list(
    auto_head = list(src = idx,       path = "/df_auto", orig = base_df, start = 1L, n = 4L),
    auto_mid  = list(src = idx,       path = "/df_auto", orig = base_df, start = 4L, n = 5L),
    auto_one  = list(src = idx,       path = "/df_auto", orig = base_df, start = 7L, n = 1L),
    chr_head  = list(src = idx,       path = "/df_chr",  orig = df_chr,  start = 1L, n = 3L),
    chr_mid   = list(src = idx,       path = "/df_chr",  orig = df_chr,  start = 5L, n = 4L),
    int_head  = list(src = idx,       path = "/df_int",  orig = df_int,  start = 1L, n = 3L),
    int_mid   = list(src = idx,       path = "/df_int",  orig = df_int,  start = 6L, n = 4L),
    alt_head  = list(src = idx,       path = "/df_alt",  orig = df_alt,  start = 1L, n = 4L),
    alt_mid   = list(src = idx,       path = "/df_alt",  orig = df_alt,  start = 3L, n = 5L),
    two_head  = list(src = idx,       path = "/df_two",  orig = df_two,  start = 1L, n = 1L),
    two_tail  = list(src = idx,       path = "/df_two",  orig = df_two,  start = 2L, n = 1L),
    root_rds  = list(src = f_root_df, path = "/",        orig = base_df, start = 3L, n = 4L),
    bgzf_rds  = list(src = f_bgzf_df, path = "/",        orig = base_df, start = 5L, n = 4L)
  )

  df_ok <- vapply(names(df_cases), function(nm) {
    cs <- df_cases[[nm]]
    got <- rdsi_extract_df_slice(cs$src, cs$path, cs$start, cs$n)
    exp_df <- cs$orig[seq.int(cs$start, length.out = cs$n), , drop = FALSE]
    identical(got, exp_df)
  }, logical(1))

  ## keep_attrs modes & error handling for rdsi_extract_df_slice:
  ## data.frame-level attrs are ALWAYS preserved; keep_attrs controls columns.
  df_ka_auto <- rdsi_extract_df_slice(idx, "/df_attrs", 3L, 4L, keep_attrs = "auto")
  df_ka_all  <- rdsi_extract_df_slice(idx, "/df_attrs", 3L, 4L, keep_attrs = "all")
  df_ka_none <- rdsi_extract_df_slice(idx, "/df_attrs", 3L, 4L, keep_attrs = "none")

  exp_df_all <- df_attrs[3:6, ]
  attr(exp_df_all$num_col, "label") <- "col_lbl"
  attr(exp_df_all$num_col, "col_meta") <- 42L

  exp_df_auto <- df_attrs[3:6, ]
  attr(exp_df_auto$num_col, "label") <- "col_lbl"

  exp_df_none_list <- unclass(df_attrs[3:6, ])
  exp_df_none_list$fac_col <- as.integer(exp_df_none_list$fac_col)
  exp_df_none_list$ord_col <- as.integer(exp_df_none_list$ord_col)
  exp_df_none_list$dt_col  <- as.numeric(exp_df_none_list$dt_col)
  exp_df_none_list$plt_col <- strip_attrs(exp_df_none_list$plt_col)
  exp_df_none <- structure(exp_df_none_list, class = "data.frame",
                           row.names = attr(df_attrs[3:6, ], "row.names"),
                           label = "df_lbl", df_meta = "always_kept")

  df_extra <- c(
    ka_auto   = identical(df_ka_auto, exp_df_auto),
    ka_all    = identical(df_ka_all, exp_df_all),
    ka_none   = identical(df_ka_none, exp_df_none),
    oob_auto  = assert_err(rdsi_extract_df_slice(idx, "/df_auto", 8L, 5L)),
    oob_chr   = assert_err(rdsi_extract_df_slice(idx, "/df_chr", 8L, 5L)),
    oob_alt   = assert_err(rdsi_extract_df_slice(idx, "/df_alt", 8L, 5L)),
    bad_start = assert_err(rdsi_extract_df_slice(idx, "/df_auto", 0L, 2L)),
    bad_n     = assert_err(rdsi_extract_df_slice(idx, "/df_auto", 1L, 0L)),
    bad_ka    = assert_err(rdsi_extract_df_slice(idx, "/df_auto", 1L, 2L, keep_attrs = "bogus"))
  )

  list(ka_mat = ka_mat, altrep_mat = altrep_mat,
       slice_misc = slice_misc, df_ok = df_ok, df_extra = df_extra)
})

## 9. Rare & bytecode serialized SXPTYPE coverage
sxptype_res <- local({
  f_sxp <- tempfile(fileext = ".rds")
  f_pers <- tempfile(fileext = ".rds")
  on.exit(unlink(c(f_sxp, f_pers)), add = TRUE)

  dots_env <- eval(
    quote({
      f <- function(...) environment()
      e <- f(1L, a = "two")
      parent.env(e) <- baseenv()
      e
    }),
    envir = new.env(parent = baseenv())
  )
  wk_key <- new.env(parent = emptyenv())
  wr <- indexrds:::make_weak_ref(wk_key, "wk_val")
  extptr <- indexRDS(file.path(test_data_dir, "test.rds"))@index
  attr(extptr, "tag_info") <- "yes"

  bc_src <- paste(
    "function(x) {",
    "  inner <- function(y) {",
    "    if (y > 0L) y + 1L else y - 1L",
    "  }",
    "  acc <- 0L",
    "  for (i in seq_len(x)) {",
    "    acc <- acc + inner(i) + inner(i)",
    "  }",
    "  acc",
    "}",
    sep = "\n"
  )
  bc_raw <- eval(parse(text = bc_src, keep.source = TRUE), envir = baseenv())
  bc_fn <- compiler::cmpfun(bc_raw, options = list(optimize = 3L))
  ## Also include a function with attributed pairlist/call in its bytecode constants
  bc_fn2 <- compiler::cmpfun(
    eval(parse(text = "function(a = 1L, b = 2L) { f <- function(u = 1L) u + a + b; f(a) + f(b) }",
               keep.source = TRUE), envir = baseenv()),
    options = list(optimize = 3L)
  )

  sxp_obj <- list(
    pkg       = as.environment("package:stats"),
    basens    = asNamespace("base"),
    empty_env = emptyenv(),
    dots_env  = dots_env,
    extptr    = extptr,
    wr1       = wr,
    wr2       = wr,
    bc_fn     = bc_fn,
    bc_fn2    = bc_fn2,
    tail      = 99L
  )
  suppressWarnings(saveRDS(sxp_obj, f_sxp, compress = FALSE))
  idx <- indexRDS(f_sxp)

  persist_key <- new.env(parent = emptyenv())
  con <- file(f_pers, "wb")
  serialize(
    list(p = persist_key, tail = 42L),
    con,
    refhook = function(x) {
      if (identical(x, persist_key)) return("my_persist_token")
      NULL
    }
  )
  close(con)
  p_idx <- indexRDS(f_pers)

  got_bc <- rdsi_extract_objs(idx, "/bc_fn")[[1L]]
  got_bc2 <- rdsi_extract_objs(idx, "/bc_fn2")[[1L]]
  got_dots_env <- rdsi_extract_objs(idx, "/dots_env")[[1L]]

  c(
    pkg_type    = rdsi_path_exists("/pkg[@@type = 'PACKAGESXP']", idx),
    pkg_ext     = identical(rdsi_extract_objs(idx, "/pkg")[[1L]], as.environment("package:stats")),
    basens_type = rdsi_path_exists("/basens[@@type = 'BASENAMESPACE_SXP']", idx),
    basens_ext  = identical(rdsi_extract_objs(idx, "/basens")[[1L]], asNamespace("base")),
    empty_type  = rdsi_path_exists("/empty_env[@@type = 'EMPTYENV_SXP']", idx),
    empty_ext   = identical(rdsi_extract_objs(idx, "/empty_env")[[1L]], emptyenv()),
    dots_ext    = is.environment(got_dots_env) &&
                  exists("...", envir = got_dots_env, inherits = FALSE) &&
                  identical(eval(quote(list(...)), envir = got_dots_env), list(1L, a = "two")),
    extptr_type = rdsi_path_exists("/extptr[@@type = 'EXTPTRSXP']", idx),
    extptr_ext  = identical(typeof(rdsi_extract_objs(idx, "/extptr")[[1L]]), "externalptr"),
    extptr_attr = identical(attr(rdsi_extract_objs(idx, "/extptr")[[1L]], "tag_info"), "yes"),
    wr_type     = rdsi_path_exists("/wr1[@@type = 'WEAKREFSXP']", idx),
    wr_ext      = identical(typeof(rdsi_extract_objs(idx, "/wr1")[[1L]]), "weakref"),
    wr_ref_type = rdsi_path_exists("/wr2[@@type = 'REFSXP']", idx),
    wr_ref_ext  = identical(typeof(rdsi_extract_objs(idx, "/wr2")[[1L]]), "weakref"),
    wr_bad_key  = assert_err(indexrds:::make_weak_ref(1L, "v")),
    pers_type   = rdsi_path_exists("/p[@@type = 'PERSISTSXP']", p_idx),
    pers_tail   = identical(rdsi_extract_objs(p_idx, "/tail")[[1L]], 42L),
    bc_ext      = is.function(got_bc) && identical(got_bc(4L), bc_fn(4L)),
    bc2_ext     = is.function(got_bc2) && identical(got_bc2(3L, 5L), bc_fn2(3L, 5L)),
    tail_ok     = identical(rdsi_extract_objs(idx, "/tail")[[1L]], 99L)
  )
})

## 10. Edge-case coverage: empty RData, native-endian RDS, zero-match,
##     chained // & empty @@class, multi-member bz2/xz & FEXTRA gz, staleness
edge_cov_res <- local({
  f_empty_rd  <- tempfile(fileext = ".RData")
  f_bin       <- tempfile(fileext = ".rds")
  f_nest      <- tempfile(fileext = ".rds")
  f_raw_src   <- tempfile(fileext = ".rds")
  f_bz1       <- tempfile(fileext = ".bz2")
  f_bz2       <- tempfile(fileext = ".bz2")
  f_mbz2      <- tempfile(fileext = ".rds")
  f_mbz2_bgzf <- tempfile(fileext = ".rds")
  f_xz1       <- tempfile(fileext = ".xz")
  f_xz2       <- tempfile(fileext = ".xz")
  f_mxz       <- tempfile(fileext = ".rds")
  f_gz        <- tempfile(fileext = ".rds")
  f_fextra    <- tempfile(fileext = ".rds")
  f_stale     <- tempfile(fileext = ".rds")
  f_stale_idx <- tempfile(fileext = ".rdsi")
  f_gone      <- tempfile(fileext = ".rds")
  f_gone_idx  <- tempfile(fileext = ".rdsi")
  on.exit(unlink(c(f_empty_rd, f_bin, f_nest, f_raw_src, f_bz1, f_bz2, f_mbz2,
                   f_mbz2_bgzf, f_xz1, f_xz2, f_mxz, f_gz, f_fextra,
                   f_stale, f_stale_idx, f_gone, f_gone_idx)), add = TRUE)

  ## 1. Empty .RData (NILVALUE_SXP root)
  save(list = character(0), file = f_empty_rd, compress = FALSE)
  idx_empty_rd <- indexRDS(f_empty_rd)

  ## 2. Native-endian ('B', xdr = FALSE) RDS
  bin_obj <- list(a = 1:5, b = c("hi", "there", "world"), c = c(1.5, 2.5, 3.5))
  con_bin <- file(f_bin, "wb")
  serialize(bin_obj, con_bin, xdr = FALSE)
  close(con_bin)
  idx_bin <- indexRDS(f_bin)

  ## 4 & 5. Zero-match extract/inspect, chained // dedup, [@@class = '']
  nest_obj <- list(
    a = list(
      b = list(a = list(b = 1L)),
      c = structure(1L, class = c("", "foo"))
    )
  )
  saveRDS(nest_obj, f_nest, compress = FALSE)
  idx_nest <- indexRDS(f_nest)
  chained_paths <- rdsi_normalize_path("//a//b", idx_nest)

  ## 6. Multi-member bz2 (level 1 + level 9), padded multi-stream xz, non-BGZF FEXTRA gz
  mc_obj <- list(head = seq_len(2000L), tail = "end_marker")
  saveRDS(mc_obj, f_raw_src, compress = FALSE)
  raw_bytes <- readBin(f_raw_src, "raw", file.info(f_raw_src)$size)
  mid <- length(raw_bytes) %/% 2L
  part1 <- raw_bytes[seq_len(mid)]
  part2 <- raw_bytes[seq.int(mid + 1L, length(raw_bytes))]

  con1 <- bzfile(f_bz1, "wb", compression = 1L); writeBin(part1, con1); close(con1)
  con2 <- bzfile(f_bz2, "wb", compression = 9L); writeBin(part2, con2); close(con2)
  writeBin(c(readBin(f_bz1, "raw", file.info(f_bz1)$size),
             readBin(f_bz2, "raw", file.info(f_bz2)$size)), f_mbz2)
  idx_mbz2 <- indexRDS(f_mbz2)
  rdsi_recompress(f_mbz2, f_mbz2_bgzf, format = "bgzf")

  con1 <- xzfile(f_xz1, "wb"); writeBin(part1, con1); close(con1)
  con2 <- xzfile(f_xz2, "wb"); writeBin(part2, con2); close(con2)
  writeBin(c(readBin(f_xz1, "raw", file.info(f_xz1)$size),
             as.raw(c(0L, 0L, 0L, 0L)),
             readBin(f_xz2, "raw", file.info(f_xz2)$size)), f_mxz)
  idx_mxz <- indexRDS(f_mxz)

  saveRDS(mc_obj, f_gz, compress = "gzip")
  gz_bytes <- readBin(f_gz, "raw", file.info(f_gz)$size)
  gz_bytes[4L] <- as.raw(bitwOr(as.integer(gz_bytes[4L]), 4L)) # FEXTRA
  fextra_hdr <- as.raw(c(0x06, 0x00, charToRaw("XY"), 0x02, 0x00, 0x00, 0x00))
  writeBin(c(gz_bytes[1L:10L], fextra_hdr, gz_bytes[11L:length(gz_bytes)]), f_fextra)
  idx_fextra <- indexRDS(f_fextra)

  ## 7. Freshness explicit-file arg, mtime-only tolerance & size/missing stale inspectRDS
  saveRDS(bin_obj, f_stale, compress = FALSE)
  idx_stale0 <- indexRDS(f_stale)
  rdsi_save_index(idx_stale0, f_stale_idx)
  Sys.setFileTime(f_stale, Sys.time() + 120)
  idx_mtime <- rdsi_load_index(file = f_stale, index_file = f_stale_idx, check_freshness = FALSE)
  mtime_still_fresh <- isTRUE(rdsi_check_freshness(idx_mtime, error = FALSE))
  saveRDS(c(bin_obj, list(extra = 1:100)), f_stale, compress = FALSE)
  idx_size_stale <- rdsi_load_index(file = f_stale, index_file = f_stale_idx, check_freshness = FALSE)
  size_str <- capture.output(inspectRDS(idx_size_stale))

  saveRDS(bin_obj, f_gone, compress = FALSE)
  idx_gone0 <- indexRDS(f_gone)
  rdsi_save_index(idx_gone0, f_gone_idx)
  unlink(f_gone)
  idx_gone <- rdsi_load_index(file = f_gone, index_file = f_gone_idx, check_freshness = FALSE)
  gone_str <- capture.output(inspectRDS(idx_gone))

  c(
    empty_rd_paths  = identical(rdsi_all_elt_paths(idx_empty_rd), "/"),
    empty_rd_ext    = is.null(rdsi_extract_objs(idx_empty_rd, "/")[[1L]]),
    empty_rd_str    = any(grepl("NILVALUE_SXP", capture.output(inspectRDS(idx_empty_rd)), fixed = TRUE)),
    bin_ext         = identical(rdsi_extract_objs(idx_bin, "/b")[[1L]], bin_obj$b),
    bin_slice_int   = identical(rdsi_extract_slice(idx_bin, "/a", 2L, 3L)[[1L]], 2:4),
    bin_slice_chr   = identical(rdsi_extract_slice(idx_bin, "/b", 2L, 2L)[[1L]], c("there", "world")),
    zero_ext_objs   = identical(rdsi_extract_objs(idx_nest, "/no_such_elt"), list()),
    zero_inspect    = any(grepl("No matches", capture.output(inspectRDS(idx_nest, rdsipath = "/no_such_elt")), fixed = TRUE)),
    chained_desc    = identical(chained_paths, c("/a/b", "/a/b/a/b")),
    empty_class_hit = isTRUE(rdsi_path_exists("//c[@@class = '']", idx_nest)),
    empty_class_mis = isFALSE(rdsi_path_exists("/a[@@class = '']", idx_nest)),
    mbz2_ext        = identical(rdsi_extract_objs(idx_mbz2, "/tail")[[1L]], "end_marker"),
    mbz2_recomp     = identical(readRDS(f_mbz2_bgzf), mc_obj),
    mxz_ext         = identical(rdsi_extract_objs(idx_mxz, "/tail")[[1L]], "end_marker"),
    fextra_gz_ext   = identical(rdsi_extract_objs(idx_fextra, "/tail")[[1L]], "end_marker"),
    fresh_explicit  = isTRUE(rdsi_check_freshness(idx_bin, file = f_bin, error = FALSE)),
    stale_explicit  = isFALSE(rdsi_check_freshness(idx_bin, file = f_nest, error = FALSE)),
    mtime_tolerant  = mtime_still_fresh,
    stale_size_str  = any(grepl("size mismatch", size_str, ignore.case = TRUE)),
    stale_gone_str  = any(grepl("unreadable|missing", gone_str, ignore.case = TRUE))
  )
})

## Tabulate & report
path_cols <- c("parse_ok", "lookup_ok", "extract_ok", "extract_atomic_ok")
all_checks <- c(idx_df$passed, err_df$passed, unlist(path_res[, path_cols]),
                rt_ok, dup_ok, str_df$passed, stale_ok, persist_mat,
                slice_extra_mat, writer_res$mat, writer_res$extra,
                recomp_res$mat, recomp_res$errs,
                slice_api_res$ka_mat, slice_api_res$altrep_mat,
                slice_api_res$slice_misc, slice_api_res$df_ok,
                slice_api_res$df_extra, sxptype_res, edge_cov_res)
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
                 recomp_mat = recomp_res$mat, recomp_errs = recomp_res$errs,
                 slice_ka = slice_api_res$ka_mat, slice_misc = slice_api_res$slice_misc,
                 slice_altrep = slice_api_res$altrep_mat,
                 df_slice = slice_api_res$df_ok, df_slice_extra = slice_api_res$df_extra,
                 sxptype = sxptype_res, edge_cov = edge_cov_res)
  for (nm in names(checks)) {
    if (any(!checks[[nm]], na.rm = TRUE)) {
      cat(nm, ":\n")
      print(checks[[nm]])
    }
  }
  stop(sprintf("%d R test(s) failed.", n_fail))
}
