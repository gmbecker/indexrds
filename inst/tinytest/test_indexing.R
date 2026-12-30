source("helpers.R", local = TRUE)

## Valid indexing fixtures (index_cases.tsv)
idx_df <- read_tsv("index_cases.tsv")
invisible(lapply(idx_df$file, function(f) {
  expect_true(is(indexRDS(file.path(test_data_dir, f)), "indexRDS"), info = f)
}))

## Corrupt & unsupported fixtures (error_cases.tsv)
err_df <- read_tsv("error_cases.tsv")
invisible(mapply(function(f, code) {
  needle <- sprintf("(code %s)", code)
  if (code == "stream_reject") needle <- "Error opening file for indexing"
  expect_error(indexRDS(file.path(test_data_dir, f)), pattern = needle, fixed = TRUE, info = f)
}, err_df$file, err_df$code))

## Empty .RData (NILVALUE_SXP root)
with_temp_file(".RData", function(f) {
  save(list = character(0), file = f, compress = FALSE)
  idx <- indexRDS(f)
  expect_identical(rdsi_all_elt_paths(idx), "/")
  expect_null(rdsi_extract_objs(idx, "/")[[1L]])
  expect_true(any(grepl("NILVALUE_SXP", capture.output(inspectRDS(idx)), fixed = TRUE)))
})

## Native-endian ('B', xdr = FALSE) RDS indexing, extraction & slicing
bin_obj <- list(a = 1:5, b = c("hi", "there", "world"), c = c(1.5, 2.5, 3.5))
with_temp_file(".rds", function(f) {
  con <- file(f, "wb")
  serialize(bin_obj, con, xdr = FALSE)
  close(con)
  idx <- indexRDS(f)
  expect_identical(rdsi_extract_objs(idx, "/b")[[1L]], bin_obj$b)
  expect_identical(rdsi_extract_slice(idx, "/a", 2L, 3L)[[1L]], 2:4)
  expect_identical(rdsi_extract_slice(idx, "/b", 2L, 2L)[[1L]], c("there", "world"))
})
