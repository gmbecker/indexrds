#!/usr/bin/env Rscript
# Generate all 5 benchmark RDS datasets (raw, gz, bz2, bgzf, xz, blockxz) into
# out_dir (default: bench_data) at size multiplier `scale` (default: 1.0),
# running cases in parallel (default: up to 5 cores, capped at 6).

file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
script_dir <- "inst/bench"
if (length(file_arg) >= 1L) {
  script_dir <- dirname(sub("^--file=", "", file_arg[1L]))
}

source(file.path(script_dir, "gen_helpers.R"))
for (f in c(
  "gen_01_wide_df.R",
  "gen_02_s4_genomics.R",
  "gen_03_lm_model.R",
  "gen_04_sim_archive.R",
  "gen_05_string_heavy.R"
)) {
  source(file.path(script_dir, f))
}

cfg <- parse_gen_args()
scale_tag <- sprintf("_scale_%.2f", cfg$scale)
generators <- list(
  "01_wide_df"      = gen_01_wide_df,
  "02_s4_genomics"  = gen_02_s4_genomics,
  "03_lm_model"     = gen_03_lm_model,
  "04_sim_archive"  = gen_04_sim_archive,
  "05_string_heavy" = gen_05_string_heavy
)

ncores <- min(cfg$ncores, length(generators))
cat(sprintf("Generating %d datasets at scale=%g using %d core(s)...\n",
            length(generators), cfg$scale, ncores))

res <- parallel::mclapply(names(generators), function(nm) {
  out_file <- file.path(cfg$out_dir, paste0(nm, scale_tag, ".rds"))
  cat("=== Generating", basename(out_file), sprintf("(scale=%g, force=%s)", cfg$scale, cfg$force), "===\n")
  generators[[nm]](file = out_file, scale = cfg$scale, force = cfg$force)
  gc(FALSE)
  nm
}, mc.cores = ncores)

errs <- vapply(res, function(x) inherits(x, "try-error") || is.null(x), logical(1L))
if (any(errs)) {
  stop("Benchmark generation failed for: ", paste(names(generators)[errs], collapse = ", "))
}

cat("\nAll benchmark datasets generated in:", cfg$out_dir, "\n")
