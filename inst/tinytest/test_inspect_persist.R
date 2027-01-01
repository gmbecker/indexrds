source("helpers.R", local = TRUE)

## inspectRDS golden output (str_cases.tsv), file-path & str() dispatch
norm_hdr <- function(x) {
  x[1L] <- sub("^RDSI for (?:.*/)?test_data/", "RDSI for test_data/", x[1L])
  x
}

str_df <- read_tsv("str_cases.tsv")
invisible(mapply(function(fixture, rdsipath, max_depth, max_kids, expected_file) {
  fpath <- file.path(test_data_dir, fixture)
  idx <- indexRDS(fpath)
  rp <- NULL
  if (rdsipath != "-") rp <- rdsipath
  exp_l <- norm_hdr(readLines(file.path(test_data_dir, expected_file), warn = FALSE))
  tag <- paste(fixture, rdsipath, expected_file)

  expect_identical(
    norm_hdr(capture.output(inspectRDS(idx, max_depth = max_depth, max_kids = max_kids, rdsipath = rp))),
    exp_l, info = paste(tag, "indexRDS")
  )
  expect_identical(
    norm_hdr(capture.output(inspectRDS(fpath, max_depth = max_depth, max_kids = max_kids, rdsipath = rp))),
    exp_l, info = paste(tag, "filepath")
  )
  expect_identical(
    norm_hdr(capture.output(str(idx, max_depth = max_depth, max_kids = max_kids, rdsipath = rp))),
    exp_l, info = paste(tag, "str()")
  )
}, str_df$fixture, str_df$rdsipath, as.integer(str_df$max_depth),
   as.integer(str_df$max_kids), str_df$expected_file))

## Zero-match inspectRDS
test_idx <- indexRDS(file.path(test_data_dir, "test.rds"))
expect_true(any(grepl("No matches", capture.output(inspectRDS(test_idx, rdsipath = "/no_such_elt")), fixed = TRUE)))

## .rdsi persistence round-trip & golden format stability
persist_fx <- c("test.rds", "zran_multi_gz.rds", "multi_bgzf.rds", "multi_bz2.rds", "multi_xz.rds", "test.RData")
invisible(lapply(persist_fx, function(fx) {
  fpath <- file.path(test_data_dir, fx)
  zspan <- 1024 * 1024
  if (fx == "zran_multi_gz.rds") zspan <- 3 * 1024 * 1024
  with_temp_file(".rdsi", function(tmp1) {
    with_temp_file(".rdsi", function(tmp2) {
      fresh_idx <- indexRDS(fpath, zran_span = zspan)
      rdsi_save_index(fresh_idx, tmp1)
      reloaded <- rdsi_load_index(file = fpath, index_file = tmp1)
      rdsi_save_index(reloaded, tmp2)

      expect_identical(readBin(tmp1, "raw", file.info(tmp1)$size),
                       readBin(tmp2, "raw", file.info(tmp2)$size),
                       info = paste(fx, "roundtrip"))

      if (.Platform$endian == "little") {
        golden <- paste0(fpath, ".rdsi")
        expect_true(is(rdsi_load_index(file = fpath, index_file = golden), "indexRDS"),
                    info = paste(fx, "golden load"))
        expect_identical(read_rdsi_masked(golden), read_rdsi_masked(tmp1),
                         info = paste(fx, "golden bytes"))
      }
    })
  })
}))

## Staleness regressions against golden test.rds.rdsi
if (.Platform$endian == "little") {
  gold_rdsi <- file.path(test_data_dir, "test.rds.rdsi")
  f_same_sz <- file.path(test_data_dir, "corrupt/01_bad_header_mode.rds")
  f_diff_sz <- file.path(test_data_dir, "grow_test.rds")

  expect_error(rdsi_load_index(file = f_same_sz, index_file = gold_rdsi))
  stale_fp_idx <- rdsi_load_index(file = f_same_sz, index_file = gold_rdsi, check_freshness = FALSE)
  stale_sz_idx <- rdsi_load_index(file = f_diff_sz, index_file = gold_rdsi, check_freshness = FALSE)
  stale_str <- capture.output(inspectRDS(stale_fp_idx))

  expect_false(rdsi_check_freshness(stale_fp_idx, error = FALSE))
  expect_error(rdsi_check_freshness(stale_fp_idx, error = TRUE))
  expect_equal(length(stale_str), 2L)
  expect_true(any(grepl("stale|fingerprint|modified", stale_str, ignore.case = TRUE)))
  expect_false(rdsi_check_freshness(stale_sz_idx, error = FALSE))
  expect_error(rdsi_check_freshness(stale_sz_idx, error = TRUE))
}

## Parameterized freshness/staleness battery (explicit file, mtime tolerance, size mismatch, missing file)
base_obj <- list(a = 1:5, b = c("x", "y"))
stale_cases <- list(
  mtime_tolerant = list(
    mutate = function(f) Sys.setFileTime(f, Sys.time() + 120),
    fresh  = TRUE,
    pat    = NULL
  ),
  size_mismatch = list(
    mutate = function(f) saveRDS(c(base_obj, list(extra = 1:100)), f, compress = FALSE),
    fresh  = FALSE,
    pat    = "size mismatch"
  ),
  missing_file = list(
    mutate = function(f) unlink(f),
    fresh  = FALSE,
    pat    = "unreadable|missing"
  )
)

invisible(lapply(names(stale_cases), function(nm) {
  cs <- stale_cases[[nm]]
  with_temp_file(".rds", function(f) {
    with_temp_file(".rdsi", function(f_idx) {
      saveRDS(base_obj, f, compress = FALSE)
      idx0 <- indexRDS(f)
      rdsi_save_index(idx0, f_idx)
      cs$mutate(f)
      idx <- rdsi_load_index(file = f, index_file = f_idx, check_freshness = FALSE)
      expect_identical(rdsi_check_freshness(idx, error = FALSE), cs$fresh, info = paste(nm, "fresh"))
      if (!is.null(cs$pat)) {
        expect_true(any(grepl(cs$pat, capture.output(inspectRDS(idx)), ignore.case = TRUE)),
                    info = paste(nm, "inspect"))
      }
    })
  })
}))

## Explicit file argument to rdsi_check_freshness
with_temp_file(".rds", function(f1) {
  with_temp_file(".rds", function(f2) {
    saveRDS(base_obj, f1, compress = FALSE)
    saveRDS(list(z = 1:20), f2, compress = FALSE)
    idx1 <- indexRDS(f1)
    expect_true(rdsi_check_freshness(idx1, file = f1, error = FALSE))
    expect_false(rdsi_check_freshness(idx1, file = f2, error = FALSE))
  })
})

## Rotating active_stream pool (> RDSI_ACTIVE_STREAM_POOL_SIZE = 8 handles) + close()
local({
  n_handles <- 12L
  fs <- vapply(seq_len(n_handles), function(k) tempfile(fileext = ".rds"), character(1L))
  on.exit(unlink(fs), add = TRUE)
  idxs <- vector("list", n_handles)
  for (k in seq_len(n_handles)) {
    saveRDS_bgzf(list(val = k * 10L, tag = paste0("h", k)), fs[k])
    idxs[[k]] <- indexRDS(fs[k])
  }
  ## Extract across all 12 handles (forces LRU eviction of earliest streams)
  for (k in seq_len(n_handles)) {
    expect_identical(rdsi_extract_objs(idxs[[k]], "/val")[[1L]], k * 10L,
                     info = paste("pool pass 1 handle", k))
  }
  ## Re-extract from evicted handle 1 and explicitly close + re-open handle 12
  expect_identical(rdsi_extract_objs(idxs[[1L]], "/tag")[[1L]], "h1", info = "pool reopen evicted")
  close(idxs[[n_handles]])
  expect_identical(rdsi_extract_objs(idxs[[n_handles]], "/tag")[[1L]], paste0("h", n_handles),
                   info = "pool reopen after close()")
  for (k in seq_len(n_handles)) close(idxs[[k]])
})
