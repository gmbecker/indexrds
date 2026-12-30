# Case 5: High-cardinality string-heavy object (~135 MB uncompressed at scale = 1)
# 1M * scale unique barcodes + descriptive strings alongside compact summary/metadata.

gen_05_string_heavy <- function(file, scale = 1.0, force = FALSE) {
  if (!isTRUE(force) && all(file.exists(bench_variant_paths(file)))) {
    cat(sprintf("Skipping existing %s (all variants present)\n", basename(file)))
    return(invisible(NULL))
  }
  set.seed(505L)

  n <- max(10L, as.integer(round(1000000 * scale)))
  idx <- seq_len(n)

  barcodes <- sprintf(
    "BC-%08x-%08x-%04x",
    idx,
    bitwXor((idx %% 1000000L) * 2003L, 0x5a5a5a5aL),
    idx %% 65536L
  )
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

  write_bench_rds(obj, file, force = force)
}
