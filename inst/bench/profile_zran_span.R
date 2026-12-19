#!/usr/bin/env Rscript
# zran span-size sweep profiling harness for indexrds vs readRDS.
# Usage: Rscript inst/bench/profile_zran_span.R [data_dir] [n_reps]
# Also supports single-subprocess mode for isolated peak-RSS measurement:
#   Rscript inst/bench/profile_zran_span.R --single <case_id> <mode:base|rdsi> <data_dir> <zran_span>

library(indexrds)

file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
this_script <- if (length(file_arg) >= 1L) sub("^--file=", "", file_arg[1L]) else "inst/bench/profile_zran_span.R"
source(file.path(dirname(this_script), "bench_cases.R"))

args <- commandArgs(trailingOnly = TRUE)

# Subprocess worker mode for isolated peak RSS + cold-R-session timing
if (length(args) >= 5L && identical(args[1L], "--single")) {
  case_id <- args[2L]
  mode <- args[3L]
  data_dir <- args[4L]
  zran_span <- as.numeric(args[5L])
  cs <- cases[[case_id]]
  fpath <- file.path(data_dir, storage_file(cs, "zran"))
  if (mode == "base") {
    t0 <- proc.time()[["elapsed"]]
    res <- cs$base(fpath)
    t1 <- proc.time()[["elapsed"]]
    cat(sprintf("ELAPSED=%.6f\n", t1 - t0))
  } else {
    t0 <- proc.time()[["elapsed"]]
    idx <- indexRDS(fpath, zran_span = zran_span)
    t1 <- proc.time()[["elapsed"]]
    res <- cs$rdsi_extract(idx)
    t2 <- proc.time()[["elapsed"]]
    cat(sprintf("INDEX=%.6f EXTRACT=%.6f TOTAL=%.6f\n", t1 - t0, t2 - t1, t2 - t0))
  }
  quit(save = "no", status = 0L)
}

data_dir <- if (length(args) >= 1L) args[1L] else "inst/bench/data"
n_reps <- if (length(args) >= 2L) as.integer(args[2L]) else 3L

target_cases <- c("sim_archive", "wide_df")
spans <- c(
  "256KB" = 256 * 1024,
  "512KB" = 512 * 1024,
  "1MB"   = 1024 * 1024,
  "2MB"   = 2 * 1024 * 1024,
  "4MB"   = 4 * 1024 * 1024
)

rows <- list()
for (cid in target_cases) {
  cs <- cases[[cid]]
  fpath <- file.path(data_dir, storage_file(cs, "zran"))
  if (!file.exists(fpath)) {
    stop("Missing benchmark file: ", fpath, " (run Rscript inst/bench/gen_all.R first)")
  }
  size_mb <- file.info(fpath)$size / (1024^2)

  # Measure baseline readRDS once per case (independent of zran_span)
  res_base <- cs$base(fpath)
  base_t <- numeric(n_reps)
  base_rss <- numeric(n_reps)
  for (r in seq_len(n_reps)) {
    b <- run_timed_rscript(this_script, c("--single", cid, "base", data_dir, "0"))
    base_rss[r] <- b$rss_mb
    el <- grep("^ELAPSED=", b$out, value = TRUE)
    base_t[r] <- as.numeric(sub("^ELAPSED=", "", el[1L]))
  }
  mb_base <- median(base_t)
  rss_b <- median(base_rss)

  for (sp_name in names(spans)) {
    sp_bytes <- spans[[sp_name]]

    # 1. Exact correctness check at this span
    idx <- indexRDS(fpath, zran_span = sp_bytes)
    res_rdsi <- cs$rdsi_extract(idx)
    if (!identical(res_base, res_rdsi)) {
      stop("Result mismatch on case ", cid, " (span=", sp_name, ")!")
    }

    # 2. Isolated subprocess timings + peak RSS (median of n_reps)
    idx_t <- numeric(n_reps)
    ext_t <- numeric(n_reps)
    tot_t <- numeric(n_reps)
    rdsi_rss <- numeric(n_reps)

    for (r in seq_len(n_reps)) {
      x <- run_timed_rscript(
        this_script,
        c("--single", cid, "rdsi", data_dir, format(sp_bytes, scientific = FALSE))
      )
      rdsi_rss[r] <- x$rss_mb
      ln <- grep("^INDEX=", x$out, value = TRUE)
      vals <- as.numeric(strsplit(gsub("[A-Z]+=", "", ln[1L]), " ")[[1L]])
      idx_t[r] <- vals[1L]
      ext_t[r] <- vals[2L]
      tot_t[r] <- vals[3L]
    }

    mb_idx <- median(idx_t)
    mb_ext <- median(ext_t)
    mb_tot <- median(tot_t)
    rss_r <- median(rdsi_rss)

    rows[[paste0(cid, "_", sp_name)]] <- data.frame(
      case = cs$label,
      span = sp_name,
      size_MB = round(size_mb, 1),
      base_s = round(mb_base, 3),
      idx_s = round(mb_idx, 4),
      ext_s = round(mb_ext, 4),
      tot_s = round(mb_tot, 4),
      speedup_tot = round(mb_base / mb_tot, 2),
      speedup_ext = round(mb_base / mb_ext, 1),
      breakeven_reads = round(max(0, (mb_base - mb_idx) / mb_ext), 1),
      base_RSS_MB = round(rss_b, 1),
      rdsi_RSS_MB = round(rss_r, 1),
      RSS_ratio = round(rss_b / rss_r, 1),
      stringsAsFactors = FALSE
    )
  }
}

res_df <- do.call(rbind, rows)
rownames(res_df) <- NULL
cat("\n=== zran span sweep (median of", n_reps, "fresh R subprocesses) ===\n")
print(res_df, row.names = FALSE, right = TRUE)
