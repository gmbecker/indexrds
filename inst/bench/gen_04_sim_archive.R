# Case 4: Multi-run simulation / CV archive (~245 MB uncompressed at scale = 1)
# Both n_runs and draws columns (nc) scale by sqrt(scale) for O(scale) total size.

gen_04_sim_archive <- function(file, scale = 1.0, force = FALSE) {
  if (!isTRUE(force) && all(file.exists(bench_variant_paths(file)))) {
    cat(sprintf("Skipping existing %s (all variants present)\n", basename(file)))
    return(invisible(NULL))
  }
  set.seed(404L)

  s_root <- sqrt(scale)
  n_runs <- max(20L, as.integer(round(100 * s_root)))
  nc <- max(20L, as.integer(round(600 * s_root)))
  runs <- vector("list", n_runs)
  names(runs) <- sprintf("run_%03d", seq_len(n_runs))

  for (i in seq_len(n_runs)) {
    nr <- 500L
    if ((i %% 20L) == 0L) nr <- 1000L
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

  write_bench_rds(runs, file, force = force)
}
