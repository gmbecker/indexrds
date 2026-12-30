if (requireNamespace("tinytest", quietly = TRUE)) {
  td <- "tests/test_data"
  if (dir.exists("test_data")) td <- "test_data"
  Sys.setenv(INDEXRDS_TEST_DATA_DIR = normalizePath(td, mustWork = TRUE))
  tinytest::test_package("indexrds")
}
