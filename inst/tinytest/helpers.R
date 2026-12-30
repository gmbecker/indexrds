library(indexrds)

resolve_test_data_dir <- function() {
  env_dir <- Sys.getenv("INDEXRDS_TEST_DATA_DIR", unset = "")
  if (nzchar(env_dir) && dir.exists(env_dir)) return(env_dir)
  for (cand in c("../../tests/test_data", "test_data", "tests/test_data")) {
    if (dir.exists(cand)) return(normalizePath(cand, mustWork = TRUE))
  }
  stop("Cannot locate tests/test_data directory")
}

test_data_dir <- resolve_test_data_dir()

read_tsv <- function(fname) {
  read.table(file.path(test_data_dir, fname), header = TRUE, sep = "\t",
             quote = "", comment.char = "#", colClasses = "character",
             stringsAsFactors = FALSE)
}

load_orig <- function(fpath) {
  if (grepl("\\.rdata$", fpath, ignore.case = TRUE)) {
    e <- new.env(parent = emptyenv())
    load(fpath, envir = e)
    return(as.list(e, all.names = TRUE))
  }
  readRDS(fpath)
}

expect_extracted <- function(got, exp_val, mode, info = NULL) {
  switch(mode,
    identical = expect_identical(got, exp_val, info = info),
    env       = expect_true(isTRUE(all.equal(got, exp_val, all.names = TRUE, tolerance = 0)), info = info),
    fn        = expect_true(isTRUE(all.equal(got, exp_val, check.environment = FALSE, tolerance = 0)), info = info),
    expect_true(FALSE, info = paste("Unknown cmp_mode:", mode, info))
  )
}

eval_expected <- function(orig, expr) {
  if (is.null(orig) || expr == "-") return(NULL)
  eval(parse(text = expr), envir = list2env(list(orig = orig), parent = baseenv()))
}

read_rdsi_masked <- function(path) {
  b <- readBin(path, "raw", file.info(path)$size)
  b[32L:39L] <- as.raw(0L) # mask 8-byte target_mtime header field
  b
}

with_temp_file <- function(ext, fn) {
  f <- tempfile(fileext = ext)
  on.exit(unlink(f), add = TRUE)
  fn(f)
}

strip_attrs <- function(x) {
  attributes(x) <- NULL
  x
}

check_codec_magic <- function(fpath, codec) {
  switch(codec,
    bgzf    = identical(readBin(fpath, "raw", n = 14L)[c(1L, 2L, 13L, 14L)],
                        as.raw(c(0x1f, 0x8b, 0x42, 0x43))),
    blockxz = identical(readBin(fpath, "raw", n = 6L),
                        as.raw(c(0xfd, 0x37, 0x7a, 0x58, 0x5a, 0x00))),
    FALSE
  )
}

run_file_battery <- function(fpath, orig, codec = NULL, cmp = "identical",
                             ref_idx = NULL, slice = NULL, label = fpath) {
  idx <- indexRDS(fpath)
  with_temp_file(".rdsi", function(f_rdsi) {
    rdsi_save_index(idx, f_rdsi)
    idx_rt <- rdsi_load_index(fpath, f_rdsi)

    nms <- names(orig)
    edge_nms <- c(nms[[1L]], nms[[length(nms)]])
    edge_paths <- paste0("/", edge_nms)

    expect_extracted(load_orig(fpath), orig, cmp, info = paste(label, "reload"))
    if (!is.null(codec)) {
      expect_true(check_codec_magic(fpath, codec), info = paste(label, "magic"))
    }

    idx_paths <- rdsi_all_elt_paths(idx)
    str_body <- capture.output(inspectRDS(idx))[-1L]
    if (!is.null(ref_idx)) {
      expect_identical(idx_paths, rdsi_all_elt_paths(ref_idx), info = paste(label, "paths"))
      expect_identical(str_body, capture.output(inspectRDS(ref_idx))[-1L], info = paste(label, "inspect"))
    } else {
      expect_true(all(vapply(paste0("/", nms), rdsi_path_exists, logical(1), index = idx)),
                  info = paste(label, "paths"))
      expect_true(all(vapply(edge_nms, function(nm) any(grepl(nm, str_body, fixed = TRUE)), logical(1))),
                  info = paste(label, "inspect"))
    }

    mapply(function(p, nm) {
      expect_extracted(rdsi_extract_objs(idx, p)[[1L]], orig[[nm]], cmp,
                       info = paste(label, "extract", nm))
    }, edge_paths, edge_nms)

    if (!is.null(slice)) {
      expect_identical(rdsi_extract_slice(idx, slice$path, slice$start, slice$n)[[1L]],
                       slice$exp, info = paste(label, "slice"))
      expect_identical(rdsi_extract_slice(idx_rt, slice$path, slice$start, slice$n)[[1L]],
                       slice$exp, info = paste(label, "slice_rt"))
    }

    expect_true(rdsi_check_freshness(idx_rt, error = FALSE), info = paste(label, "rdsi_rt fresh"))
    expect_identical(rdsi_all_elt_paths(idx_rt), idx_paths, info = paste(label, "rdsi_rt paths"))
    expect_identical(capture.output(inspectRDS(idx_rt))[-1L], str_body, info = paste(label, "rdsi_rt inspect"))
    expect_extracted(rdsi_extract_objs(idx_rt, edge_paths[[2L]])[[1L]],
                     orig[[edge_nms[[2L]]]], cmp, info = paste(label, "rdsi_rt extract"))
  })
}
