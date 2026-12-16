#!/usr/bin/env Rscript
# Case 4: Multi-run simulation / CV archive (~245 MB uncompressed)
# 100 named runs, each with a ~2.4 MB draws matrix (5 runs larger at ~4.8 MB),
# small metrics/params lists, and an optional `converged` child for existence queries.

args <- commandArgs(trailingOnly = TRUE)
out_dir <- if (length(args) >= 1L) args[1L] else "inst/bench/data"
dir.create(out_dir, recursive = TRUE, showWarnings = FALSE)
out_file <- file.path(out_dir, "04_sim_archive.rds")

t0 <- proc.time()[["elapsed"]]
set.seed(404L)

n_runs <- 100L
large_runs <- c(10L, 25L, 42L, 73L, 88L)
runs <- vector("list", n_runs)
names(runs) <- sprintf("run_%03d", seq_len(n_runs))

for (i in seq_len(n_runs)) {
  nr <- if (i %in% large_runs) 1000L else 500L
  nc <- 600L
  did_converge <- (i %% 7L) != 0L

  entry <- list(
    draws = matrix(rnorm(nr * nc), nrow = nr, ncol = nc),
    metrics = list(
      rmse = runif(1L, 0.1, 1.5),
      mae = runif(1L, 0.05, 1.0),
      loglik = -runif(1L, 100, 5000),
      n_iter = sample.int(500L, 1L)
    ),
    params = list(
      lr = 10^(-runif(1L, 1, 4)),
      reg = 10^(-runif(1L, 0, 3)),
      seed = 40400L + i
    )
  )
  if (did_converge) {
    entry$converged <- TRUE
  }
  runs[[i]] <- entry
}

saveRDS(runs, out_file, compress = FALSE)

elapsed <- proc.time()[["elapsed"]] - t0
size_mb <- file.info(out_file)$size / (1024^2)
cat(sprintf("Wrote %s (%.1f MB) in %.2f s\n", out_file, size_mb, elapsed))
