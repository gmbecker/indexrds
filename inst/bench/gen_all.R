#!/usr/bin/env Rscript
# Generate all 5 benchmark RDS datasets (raw, gz, bz2, bgzf) into out_dir
# (default: inst/bench/data).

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

cat("\nAll benchmark datasets generated in:", out_dir, "\n")
