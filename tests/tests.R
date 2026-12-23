set.seed(0)


ret <- rdsi_extract_atomic_data("test_data/bare_vec.rds", "/.", 3, 7)
stopifnot(all(ret == c(3, 4, 5, 1, 2, 3, 4)))
