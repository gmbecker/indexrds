#!/usr/bin/env Rscript
# Generate gzip-compressed RDS test fixtures under tests/test_data/.
# Run `python3 src/src_tests/gen_bgzf_fixtures.py` afterwards to regenerate
# the matching BGZF fixtures (test_bgzf.rds, multi_bgzf.rds).

data_dir <- "tests/test_data"
dir.create(data_dir, recursive = TRUE, showWarnings = FALSE)

# 1. Single-span gzipped copy of test.rds
saveRDS(readRDS(file.path(data_dir, "test.rds")),
        file.path(data_dir, "test_gz.rds"),
        compress = "gzip")

# 2. Multi-checkpoint gzipped RDS (~5.6 MB uncompressed: 6 zran checkpoints at
#    default 1 MiB span, 86 BGZF blocks at 64 KiB). Perturbing every 8th
#    integer caps DEFLATE match lengths at ~32 bytes so natural Z_BLOCK
#    boundaries occur well within every 512 KiB / 1 MiB span, while still
#    compressing ~100x smaller than independent random draws.
set.seed(42L)
n <- 700000L
step <- 12L
idx <- seq(1L, n, by = step)
big_int1 <- rep_len(sample.int(100L, step, replace = TRUE), n)
big_int1[idx] <- seq_along(idx)
big_int2 <- rep_len(sample.int(100L, step, replace = TRUE), n)
big_int2[idx] <- seq_along(idx) * 3L

obj <- list(
  head_val = c(10L, 20L, 30L),
  big_int1 = big_int1,
  mid_chr  = c("middle_a", "middle_b", "middle_c"),
  big_int2 = big_int2,
  tail_val = structure(42L, note = "past_two_spans")
)

saveRDS(obj, file.path(data_dir, "zran_multi_gz.rds"), compress = "gzip")
