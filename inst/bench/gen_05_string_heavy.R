#!/usr/bin/env Rscript
# Case 5: High-cardinality string-heavy object (~135 MB uncompressed)
# 1M unique barcodes + 1M unique descriptive strings alongside compact summary/metadata.
# Stresses R's global CHARSXP interning cache during full readRDS().

args <- commandArgs(trailingOnly = TRUE)
out_dir <- "inst/bench/data"
if (length(args) >= 1L) {
  out_dir <- args[1L]
}
file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
script_dir <- "inst/bench"
if (length(file_arg) >= 1L) {
  script_dir <- dirname(sub("^--file=", "", file_arg[1L]))
}
source(file.path(script_dir, "gen_helpers.R"))

set.seed(505L)

n <- 1000000L
idx <- seq_len(n)

barcodes <- sprintf("BC-%08x-%08x-%04x", idx, bitwXor(idx * 2003L, 0x5a5a5a5aL), idx %% 65536L)
descriptions <- sprintf(
  "RECORD_%07d | cohort=%02d | event_note=observation_payload_value_%07d_verified",
  idx, (idx %% 24L) + 1L, n - idx + 1L
)
scores <- rnorm(n, mean = 100, sd = 15)

obj <- list(
  barcodes = barcodes,
  descriptions = descriptions,
  scores = scores,
  summary = list(
    n_records = n,
    mean_score = mean(scores),
    sd_score = sd(scores),
    quantiles = quantile(scores, probs = c(0.05, 0.25, 0.5, 0.75, 0.95))
  ),
  metadata = list(
    schema_version = "1.2.0",
    source = "synthetic_string_heavy_benchmark",
    unique_barcodes = TRUE
  )
)

write_bench_rds(obj, out_dir, "05_string_heavy")
