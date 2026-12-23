#!/usr/bin/env Rscript
# Generate valid and corrupt .RData test fixtures under src/src_tests/data/.

data_dir <- "src/src_tests/data"
corrupt_dir <- file.path(data_dir, "corrupt")
dir.create(corrupt_dir, recursive = TRUE, showWarnings = FALSE)

valid_path <- file.path(data_dir, "test.RData")
corrupt_path <- file.path(corrupt_dir, "13_bad_rdata_magic.RData")

env <- new.env(parent = emptyenv())
env$a <- 1:3
env$b <- list(x = c(1.5, 2.5), y = "hi")
save(list = c("a", "b"), envir = env, file = valid_path, compress = FALSE)

raw_bytes <- readBin(valid_path, what = "raw", n = file.info(valid_path)$size)
# Corrupt the 3rd byte of the 5-byte RData magic ("RDX3\n" -> "RDZ3\n")
raw_bytes[3] <- charToRaw("Z")
writeBin(raw_bytes, corrupt_path)
