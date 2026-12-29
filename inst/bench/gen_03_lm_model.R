#!/usr/bin/env Rscript
# Case 3: Fitted statistical model artifact (~215 MB uncompressed)
# Real lm() fit on 600,000 rows x 20 predictors (large qr/model/residuals, tiny coefficients/call)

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

set.seed(303L)

n <- 600000L
p <- 20L

X <- matrix(rnorm(n * p), nrow = n, ncol = p)
beta <- seq(-2, 2, length.out = p)
y <- as.vector(X %*% beta) + rnorm(n, sd = 0.5)

df <- as.data.frame(X)
names(df) <- sprintf("x%02d", seq_len(p))
df$y <- y

fit <- lm(y ~ ., data = df)

write_bench_rds(fit, out_dir, "03_lm_model")
