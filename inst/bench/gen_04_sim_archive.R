#!/usr/bin/env Rscript
# Case 4: Multi-run simulation / CV archive (~245 MB uncompressed)
# 100 named runs, each with a ~2.4 MB draws matrix (5 runs larger at ~4.8 MB),
# small metrics/params lists, and an optional `converged` child for existence queries.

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

write_bench_rds(runs, out_dir, "04_sim_archive")
