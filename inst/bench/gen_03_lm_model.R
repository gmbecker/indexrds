#!/usr/bin/env Rscript
# Case 3: Fitted statistical model artifact (~215 MB uncompressed)
# Real lm() fit on 600,000 rows x 20 predictors (large qr/model/residuals, tiny coefficients/call)

args <- commandArgs(trailingOnly = TRUE)
out_dir <- if (length(args) >= 1L) args[1L] else "inst/bench/data"
dir.create(out_dir, recursive = TRUE, showWarnings = FALSE)
out_file <- file.path(out_dir, "03_lm_model.rds")

t0 <- proc.time()[["elapsed"]]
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

saveRDS(fit, out_file, compress = FALSE)

elapsed <- proc.time()[["elapsed"]] - t0
size_mb <- file.info(out_file)$size / (1024^2)
cat(sprintf("Wrote %s (%.1f MB) in %.2f s\n", out_file, size_mb, elapsed))
