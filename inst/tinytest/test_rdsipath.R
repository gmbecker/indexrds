source("helpers.R", local = TRUE)

## Unified RDSIPath table: parse, lookup, extract, atomic slice (rdsipath_cases.tsv)
path_df <- read_tsv("rdsipath_cases.tsv")
path_blocks <- split(path_df, factor(path_df$fixture, levels = unique(path_df$fixture)))

invisible(lapply(path_blocks, function(sub_df) {
  fx <- sub_df$fixture[1L]
  idx <- NULL
  orig <- NULL
  if (fx != "-") {
    fpath <- file.path(test_data_dir, fx)
    idx <- indexRDS(fpath)
    if (any(sub_df$r_expr != "-")) orig <- load_orig(fpath)
  }

  for (i in seq_len(nrow(sub_df))) {
    r <- sub_df[i, ]
    tag <- sprintf("%s [%s] %s", fx, r$label, r$path)
    exp_val <- eval_expected(orig, r$r_expr)

    if (r$parse_ok != "-") {
      exp_v <- c(steps = NA_integer_, preds = NA_integer_)
      if (r$parse_ok == "1") {
        exp_v <- c(steps = as.integer(r$exp_steps), preds = as.integer(r$exp_preds))
      }
      expect_identical(indexrds:::rdsipath_check_parse(r$path), exp_v, info = paste(tag, "parse"))
    }

    if (!is.null(idx) && r$access_ok != "-") {
      if (r$access_ok == "0") {
        expect_error(rdsi_path_exists(r$path, idx), info = paste(tag, "lookup_err"))
      } else {
        exp_n <- 0L
        if (r$exp_elts != "empty") {
          exp_n <- length(strsplit(r$exp_elts, ",", fixed = TRUE)[[1L]])
        }
        expect_identical(rdsi_path_exists(r$path, idx), exp_n > 0L, info = paste(tag, "exists"))
        expect_equal(length(rdsi_normalize_path(r$path, idx)), exp_n, info = paste(tag, "norm_len"))
      }
    }

    if (!is.null(idx) && r$r_expr != "-") {
      got <- rdsi_extract_objs(idx, r$path)
      expect_equal(length(got), 1L, info = paste(tag, "extract_len"))
      expect_extracted(got[[1L]], exp_val, r$cmp_mode, info = paste(tag, "extract"))
    }

    if (!is.null(idx) && r$atomic_start != "-") {
      st <- as.integer(r$atomic_start)
      nw <- as.integer(r$atomic_n)
      got <- rdsi_extract_slice(idx, r$path, st, nw)
      expect_equal(length(got), 1L, info = paste(tag, "slice_len"))
      expect_identical(got[[1L]], exp_val[seq.int(st, length.out = nw)], info = paste(tag, "slice"))
    }
  }
}))

## rdsi_all_elt_paths round-trip, max_depth & duplicate/unquotable names
rt_fx <- c("test.rds", "grow_test.rds", "dup_names.rds", "test.RData", "test_v2.rds")
invisible(lapply(rt_fx, function(fx) {
  idx <- indexRDS(file.path(test_data_dir, fx))
  all_p <- rdsi_all_elt_paths(idx)
  expect_identical(all_p[1L], "/", info = paste(fx, "root"))
  expect_true(all(vapply(all_p, rdsi_path_exists, logical(1), index = idx)), info = paste(fx, "roundtrip"))
}))

dup_idx <- indexRDS(file.path(test_data_dir, "dup_names.rds"))
expect_identical(rdsi_all_elt_paths(dup_idx, max_depth = 0), "/")
expect_equal(length(rdsi_all_elt_paths(dup_idx, max_depth = 1)), 12L)

## Zero-match extract, chained // descendant dedup & empty @@class predicate
with_temp_file(".rds", function(f) {
  saveRDS(list(a = list(b = list(a = list(b = 1L)), c = structure(1L, class = c("", "foo")))),
          f, compress = FALSE)
  idx <- indexRDS(f)
  expect_identical(rdsi_extract_objs(idx, "/no_such_elt"), list())
  expect_identical(rdsi_normalize_path("//a//b", idx), c("/a/b", "/a/b/a/b"))
  expect_true(rdsi_path_exists("//c[@@class = '']", idx))
  expect_false(rdsi_path_exists("/a[@@class = '']", idx))
})
