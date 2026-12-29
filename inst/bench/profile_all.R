#!/usr/bin/env Rscript
# End-to-end profiling harness for indexrds vs readRDS across all 5 benchmark cases.
# Usage: Rscript inst/bench/profile_all.R [data_dir] [n_reps]
# Also supports single-subprocess mode for isolated peak-RSS measurement:
#   Rscript inst/bench/profile_all.R --single <case_id> <mode:base|rdsi> <data_dir>

library(indexrds)

file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
this_script <- if (length(file_arg) >= 1L) sub("^--file=", "", file_arg[1L]) else "inst/bench/profile_all.R"
source(file.path(dirname(this_script), "bench_cases.R"))

args <- commandArgs(trailingOnly = TRUE)

# Subprocess worker mode for isolated peak RSS + cold-R-session timing
if (length(args) >= 5L && identical(args[1L], "--single")) {
  case_id <- args[2L]
  storage <- args[3L]
  mode <- args[4L]
  data_dir <- args[5L]
  cs <- cases[[case_id]]
  fpath <- file.path(data_dir, storage_file(cs, storage))
  if (mode == "base") {
    t0 <- proc.time()[["elapsed"]]
    res <- cs$base(fpath)
    t1 <- proc.time()[["elapsed"]]
    cat(sprintf("ELAPSED=%.6f\n", t1 - t0))
  } else {
    t0 <- proc.time()[["elapsed"]]
    idx <- indexRDS(fpath)
    t1 <- proc.time()[["elapsed"]]
    res <- cs$rdsi_extract(idx)
    t2 <- proc.time()[["elapsed"]]
    cat(sprintf("INDEX=%.6f EXTRACT=%.6f TOTAL=%.6f\n", t1 - t0, t2 - t1, t2 - t0))
  }
  quit(save = "no", status = 0L)
}

data_dir <- if (length(args) >= 1L) args[1L] else "inst/bench/data"
n_reps <- if (length(args) >= 2L) as.integer(args[2L]) else 3L

measure_subprocess <- function(case_id, storage, mode) {
  run_timed_rscript(this_script, c("--single", case_id, storage, mode, data_dir))
}

rows <- list()
for (storage in c("raw", "zran", "bgzf", "bzip2")) {
  for (cid in names(cases)) {
    cs <- cases[[cid]]
    fpath <- file.path(data_dir, storage_file(cs, storage))
    if (!file.exists(fpath)) {
      stop("Missing benchmark file: ", fpath, " (run Rscript inst/bench/gen_all.R first)")
    }

    # 1. Exact correctness check
    res_base <- cs$base(fpath)
    idx <- indexRDS(fpath)
    res_rdsi <- cs$rdsi_extract(idx)
    if (!identical(res_base, res_rdsi)) {
      stop("Result mismatch on case ", cid, " (", storage, ")!")
    }

    # 2. Isolated subprocess timings + peak RSS (median of n_reps)
    base_t <- numeric(n_reps)
    idx_t <- numeric(n_reps)
    ext_t <- numeric(n_reps)
    tot_t <- numeric(n_reps)
    base_rss <- numeric(n_reps)
    rdsi_rss <- numeric(n_reps)

    for (r in seq_len(n_reps)) {
      b <- measure_subprocess(cid, storage, "base")
      base_rss[r] <- b$rss_mb
      el <- grep("^ELAPSED=", b$out, value = TRUE)
      base_t[r] <- as.numeric(sub("^ELAPSED=", "", el[1L]))

      x <- measure_subprocess(cid, storage, "rdsi")
      rdsi_rss[r] <- x$rss_mb
      ln <- grep("^INDEX=", x$out, value = TRUE)
      vals <- as.numeric(strsplit(gsub("[A-Z]+=", "", ln[1L]), " ")[[1L]])
      idx_t[r] <- vals[1L]
      ext_t[r] <- vals[2L]
      tot_t[r] <- vals[3L]
    }

    size_mb <- file.info(fpath)$size / (1024^2)
    mb_base <- median(base_t)
    mb_idx <- median(idx_t)
    mb_ext <- median(ext_t)
    mb_tot <- median(tot_t)
    rss_b <- median(base_rss)
    rss_r <- median(rdsi_rss)

    rows[[paste0(cid, "_", storage)]] <- data.frame(
      case = cs$label,
      mode = storage,
      size_MB = round(size_mb, 1),
      base_s = round(mb_base, 3),
      idx_s = round(mb_idx, 4),
      ext_s = round(mb_ext, 4),
      tot_s = round(mb_tot, 4),
      speedup_tot = round(mb_base / mb_tot, 1),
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
cat("\n=== indexrds vs readRDS end-to-end profile (median of", n_reps, "fresh R subprocesses) ===\n")
print(res_df, row.names = FALSE, right = TRUE)

# --- Empirical Crossover Sweep ---
format_crossover <- function(sw, time_col, base_s, prefix) {
  vals <- sw[[time_col]]
  cross_idx <- which(vals >= base_s)
  if (length(cross_idx) == 0L) {
    sprintf(
      "%s: Never crossed (even at k=%d / %.1f%% bytes, %s=%.4fs < base_s=%.4fs)",
      prefix, max(sw$k), max(sw$pct_bytes), time_col, vals[nrow(sw)], base_s
    )
  } else if (cross_idx[1L] == 1L) {
    sprintf(
      "%s: Crossed at or before k=%d (%.1f%% bytes, %s=%.4fs >= base_s=%.4fs)",
      prefix, sw$k[1L], sw$pct_bytes[1L], time_col, vals[1L], base_s
    )
  } else {
    hi <- cross_idx[1L]
    lo <- hi - 1L
    frac <- (base_s - vals[lo]) / (vals[hi] - vals[lo])
    k_star <- sw$k[lo] + frac * (sw$k[hi] - sw$k[lo])
    pct_star <- sw$pct_bytes[lo] + frac * (sw$pct_bytes[hi] - sw$pct_bytes[lo])
    sprintf("%s: ~%.1f reads (~%.1f%% of uncompressed bytes)", prefix, k_star, pct_star)
  }
}

run_crossover_sweep <- function(label, fpath, paths, ks, n_reps, uncomp_bytes = NULL) {
  if (is.null(uncomp_bytes)) {
    uncomp_bytes <- file.info(fpath)$size
  }
  # Measure baseline readRDS and one-time indexRDS
  base_times <- replicate(n_reps, {
    gc(FALSE)
    t0 <- proc.time()[["elapsed"]]
    x <- readRDS(fpath)
    dt <- proc.time()[["elapsed"]] - t0
    rm(x)
    dt
  })
  base_s <- median(base_times)

  idx_times <- replicate(n_reps, {
    t0 <- proc.time()[["elapsed"]]
    idx <- indexRDS(fpath)
    proc.time()[["elapsed"]] - t0
  })
  idx_s <- median(idx_times)
  idx <- indexRDS(fpath)

  # Compute approximate serialized byte size of each child once
  child_bytes <- vapply(paths, function(p) {
    val <- rdsi_extract_objs(idx, p)[[1L]]
    as.numeric(length(serialize(val, NULL, xdr = TRUE)))
  }, numeric(1L))
  cum_bytes <- cumsum(child_bytes)

  sweep_rows <- lapply(ks, function(k) {
    sub_paths <- paths[seq_len(k)]
    ext_times <- replicate(n_reps, {
      gc(FALSE)
      t0 <- proc.time()[["elapsed"]]
      out <- vector("list", k)
      for (j in seq_len(k)) {
        out[[j]] <- rdsi_extract_objs(idx, sub_paths[j])[[1L]]
      }
      dt <- proc.time()[["elapsed"]] - t0
      rm(out)
      dt
    })
    ext_s <- median(ext_times)
    tot_s <- idx_s + ext_s
    pct_b <- 100 * cum_bytes[k] / uncomp_bytes
    data.frame(
      k = k,
      pct_bytes = round(pct_b, 1),
      ext_s = round(ext_s, 4),
      tot_s = round(tot_s, 4),
      base_s = round(base_s, 4),
      ratio_ext_base = round(ext_s / base_s, 2),
      ratio_tot_base = round(tot_s / base_s, 2),
      stringsAsFactors = FALSE
    )
  })
  sw <- do.call(rbind, sweep_rows)

  cat(sprintf("\n=== Crossover sweep: %s (base=%.4fs, index=%.4fs) ===\n", label, base_s, idx_s))
  print(sw, row.names = FALSE, right = TRUE)
  cat(format_crossover(sw, "tot_s", base_s, "Inflection point (cold: idx+ext)"), "\n")
  cat(format_crossover(sw, "ext_s", base_s, "Inflection point (warm: ext only)"), "\n")
}

# Sweep A: 01_wide_df (raw + zran; 60 columns; 1..59 numeric/factor/logical, 60 adds 500k STRSXP)
f_df <- file.path(data_dir, "01_wide_df.rds")
f_df_gz <- file.path(data_dir, "01_wide_df_gz.rds")
df_uncomp_bytes <- file.info(f_df)$size
idx_df <- indexRDS(f_df)
df_cols <- rdsi_extract_objs(idx_df, "/@names")[[1L]]
df_ks <- c(1L, 5L, 10L, 20L, 30L, 45L, 59L, 60L)
run_crossover_sweep(
  "01_wide_df.rds [raw] (60 columns, col 60 = 500k STRSXP)",
  f_df,
  paste0("/", df_cols),
  df_ks,
  n_reps,
  uncomp_bytes = df_uncomp_bytes
)
run_crossover_sweep(
  "01_wide_df_gz.rds [zran] (60 columns, col 60 = 500k STRSXP)",
  f_df_gz,
  paste0("/", df_cols),
  df_ks,
  n_reps,
  uncomp_bytes = df_uncomp_bytes
)

# Sweep B: 04_sim_archive (raw + zran; 100 runs)
f_sim <- file.path(data_dir, "04_sim_archive.rds")
f_sim_gz <- file.path(data_dir, "04_sim_archive_gz.rds")
sim_uncomp_bytes <- file.info(f_sim)$size
idx_sim <- indexRDS(f_sim)
sim_runs <- rdsi_extract_objs(idx_sim, "/@names")[[1L]]
sim_ks <- c(1L, 5L, 10L, 25L, 50L, 75L, 100L)
run_crossover_sweep(
  "04_sim_archive.rds [raw] (100 simulation runs)",
  f_sim,
  paste0("/", sim_runs),
  sim_ks,
  n_reps,
  uncomp_bytes = sim_uncomp_bytes
)
run_crossover_sweep(
  "04_sim_archive_gz.rds [zran] (100 simulation runs)",
  f_sim_gz,
  paste0("/", sim_runs),
  sim_ks,
  n_reps,
  uncomp_bytes = sim_uncomp_bytes
)
