#!/usr/bin/env Rscript
# Case 1: Wide clinical / tabular data.frame (~200 MB uncompressed)
# 500,000 rows x 60 mixed columns (factors, ints, doubles, logicals, strings)

args <- commandArgs(trailingOnly = TRUE)
out_dir <- if (length(args) >= 1L) args[1L] else "inst/bench/data"
dir.create(out_dir, recursive = TRUE, showWarnings = FALSE)
out_file <- file.path(out_dir, "01_wide_df.rds")

t0 <- proc.time()[["elapsed"]]
set.seed(101L)

n <- 500000L
cols <- vector("list", 60L)
names(cols) <- c(
  "patient_id", "arm", "site", "age", "sex",
  sprintf("lab_%02d", 1:30),
  sprintf("score_%02d", 1:20),
  sprintf("flag_%02d", 1:4),
  "notes_code"
)

cols$patient_id <- seq_len(n)
cols$arm <- factor(sample(c("Placebo", "LowDose", "HighDose"), n, replace = TRUE))
cols$site <- factor(sample(sprintf("SITE_%02d", 1:20), n, replace = TRUE))
cols$age <- sample(18:85, n, replace = TRUE)
cols$sex <- factor(sample(c("F", "M", "U"), n, replace = TRUE, prob = c(0.49, 0.49, 0.02)))

for (i in 1:30) {
  cols[[sprintf("lab_%02d", i)]] <- rnorm(n, mean = 50 + i, sd = 10)
}
for (i in 1:20) {
  cols[[sprintf("score_%02d", i)]] <- sample.int(1000L, n, replace = TRUE)
}
for (i in 1:4) {
  cols[[sprintf("flag_%02d", i)]] <- sample(c(TRUE, FALSE), n, replace = TRUE)
}
note_vocab <- sprintf("CLIN_CODE_%04d", 1:1000)
cols$notes_code <- sample(note_vocab, n, replace = TRUE)

df <- structure(
  cols,
  class = "data.frame",
  row.names = c(NA_integer_, -n)
)

saveRDS(df, out_file, compress = FALSE)

elapsed <- proc.time()[["elapsed"]] - t0
size_mb <- file.info(out_file)$size / (1024^2)
cat(sprintf("Wrote %s (%.1f MB) in %.2f s\n", out_file, size_mb, elapsed))
