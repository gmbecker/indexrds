#!/usr/bin/env Rscript
# Generate version=2 .rds / .RData fixtures and an unsupported version=1 .rds fixture.

data_dir <- "src/src_tests/data"
corrupt_dir <- file.path(data_dir, "corrupt")
dir.create(corrupt_dir, recursive = TRUE, showWarnings = FALSE)

v2_rds <- file.path(data_dir, "test_v2.rds")
v2_rda <- file.path(data_dir, "test_v2.RData")
v1_rds <- file.path(corrupt_dir, "14_unsupported_v1.rds")

obj <- list(
  int = 1:4,
  dbl = c(1.5, 2.5),
  chr = c("alpha", "beta"),
  s3 = structure(10L, class = c("v2cls", "basecls")),
  nested = list(flag = TRUE, val = 42L)
)
saveRDS(obj, v2_rds, version = 2L, compress = FALSE)

env <- new.env(parent = emptyenv())
env$x <- 1:3
env$y <- list(msg = "v2")
save(list = c("x", "y"), envir = env, file = v2_rda, version = 2L, compress = FALSE)

# Patch format version (bytes 3..6 in XDR header: 00 00 00 02 -> 00 00 00 01)
raw_bytes <- readBin(v2_rds, what = "raw", n = file.info(v2_rds)$size)
stopifnot(identical(raw_bytes[3:6], as.raw(c(0x00, 0x00, 0x00, 0x02))))
raw_bytes[6] <- as.raw(0x01)
writeBin(raw_bytes, v1_rds)
