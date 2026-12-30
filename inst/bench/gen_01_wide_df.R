# Case 1: Wide clinical / tabular data.frame (~200 MB uncompressed at scale = 1)
# 500,000 * scale rows x 60 mixed columns (factors, ints, doubles, logicals, strings)

gen_01_wide_df <- function(file, scale = 1.0, force = FALSE) {
  if (!isTRUE(force) && all(file.exists(bench_variant_paths(file)))) {
    cat(sprintf("Skipping existing %s (all variants present)\n", basename(file)))
    return(invisible(NULL))
  }
  set.seed(101L)

  n <- max(10L, as.integer(round(500000 * scale)))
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

  write_bench_rds(df, file, force = force)
}
