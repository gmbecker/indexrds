# Case 3: Fitted statistical model artifact (~215 MB uncompressed at scale = 1)
# Real lm() fit on 600,000 * scale rows x 20 predictors

gen_03_lm_model <- function(file, scale = 1.0, force = FALSE) {
  if (!isTRUE(force) && all(file.exists(bench_variant_paths(file)))) {
    cat(sprintf("Skipping existing %s (all variants present)\n", basename(file)))
    return(invisible(NULL))
  }
  set.seed(303L)

  p <- 20L
  n <- max(p + 10L, as.integer(round(600000 * scale)))

  X <- matrix(rnorm(n * p), nrow = n, ncol = p)
  beta <- seq(-2, 2, length.out = p)
  y <- as.vector(X %*% beta) + rnorm(n, sd = 0.5)

  df <- as.data.frame(X)
  names(df) <- sprintf("x%02d", seq_len(p))
  df$y <- y

  fml <- y ~ .
  environment(fml) <- globalenv()
  fit <- lm(fml, data = df)

  write_bench_rds(fit, file, force = force)
}
