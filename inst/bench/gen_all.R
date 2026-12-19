#!/usr/bin/env Rscript
# Generate all 5 benchmark RDS files into out_dir (default: inst/bench/data)

args <- commandArgs(trailingOnly = TRUE)
out_dir <- if (length(args) >= 1L) args[1L] else "inst/bench/data"

file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
script_dir <- if (length(file_arg) >= 1L) {
  dirname(sub("^--file=", "", file_arg[1L]))
} else {
  "inst/bench"
}

scripts <- file.path(script_dir, c(
  "gen_01_wide_df.R",
  "gen_02_s4_genomics.R",
  "gen_03_lm_model.R",
  "gen_04_sim_archive.R",
  "gen_05_string_heavy.R"
))

for (s in scripts) {
  cat("=== Running", s, "===\n")
  status <- system2("Rscript", c(s, out_dir))
  if (status != 0L) stop("Script failed: ", s, " (exit ", status, ")")
}

# Create gzip-compressed counterparts (*_gz.rds) alongside each raw .rds file
raw_files <- file.path(out_dir, c(
  "01_wide_df.rds",
  "02_s4_genomics.rds",
  "03_lm_model.rds",
  "04_sim_archive.rds",
  "05_string_heavy.rds"
))

compress_rds <- function(src, dst, chunk_bytes = 4L * 1024L * 1024L) {
  in_con <- file(src, open = "rb")
  on.exit(close(in_con), add = TRUE)
  out_con <- gzfile(dst, open = "wb")
  on.exit(close(out_con), add = TRUE)
  repeat {
    buf <- readBin(in_con, what = "raw", n = chunk_bytes)
    if (length(buf) == 0L) break
    writeBin(buf, out_con)
  }
}

cat("\n=== Creating gzip-compressed counterparts ===\n")
for (rf in raw_files) {
  gzf <- sub("\\.rds$", "_gz.rds", rf)
  t0 <- proc.time()[["elapsed"]]
  compress_rds(rf, gzf)
  dt <- proc.time()[["elapsed"]] - t0
  cat(sprintf(
    "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
    basename(gzf),
    file.info(rf)$size / (1024^2),
    file.info(gzf)$size / (1024^2),
    dt
  ))
}

cat("\nAll benchmark datasets generated in:", out_dir, "\n")
