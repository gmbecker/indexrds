#!/usr/bin/env Rscript
# End-to-end profiling harness for indexrds vs readRDS across all 5 benchmark cases.
# Usage: Rscript inst/bench/profile_all.R [data_dir] [n_reps]
# Also supports single-subprocess mode for isolated peak-RSS measurement:
#   Rscript inst/bench/profile_all.R --single <case_id> <mode:base|rdsi> <data_dir>

library(indexrds)

# Define the 5 realistic workflows (both readRDS baseline and indexrds equivalents)
cases <- list(
  wide_df = list(
    file = "01_wide_df.rds",
    label = "01_wide_df (arm summary)",
    base = function(f) {
      df <- readRDS(f)
      nms <- names(df)
      stopifnot(all(c("arm", "lab_01", "lab_15") %in% nms))
      list(
        n_cols = length(nms),
        lab_01 = tapply(df$lab_01, df$arm, mean),
        lab_15 = tapply(df$lab_15, df$arm, sd)
      )
  },
  # interrogate the object for available columns
  # then retrieve only the 3 columns required for a particular
    rdsi_extract = function(idx) {
      nms <- rdsi_extract_objs(idx, "/@names")[[1L]]
      stopifnot(all(c("arm", "lab_01", "lab_15") %in% nms))
      arm <- rdsi_extract_objs(idx, "/arm")[[1L]]
      lab01 <- rdsi_extract_objs(idx, "/lab_01")[[1L]]
      lab15 <- rdsi_extract_objs(idx, "/lab_15")[[1L]]
      list(
        n_cols = length(nms),
        lab_01 = tapply(lab01, arm, mean),
        lab_15 = tapply(lab15, arm, sd)
      )
    }
  ),

  s4_genomics = list(
    file = "02_s4_genomics.rds",
    label = "02_s4_genomics (QC audit)",
    base = function(f) {
      se <- readRDS(f)
      meta <- attr(se, "metadata")
      cd <- attr(se, "colData")
      biotype <- attr(se, "rowData")$biotype
      list(
        study_id = meta$study_id,
        aligner = meta$pipeline$aligner,
        qc_tab = table(cd$condition, cd$qc_pass),
        biotypes = table(biotype)
      )
    },
    rdsi_extract = function(idx) {
      meta <- rdsi_extract_objs(idx, "/@metadata")[[1L]]
      cd <- rdsi_extract_objs(idx, "/@colData")[[1L]]
      biotype <- rdsi_extract_objs(idx, "/@rowData/biotype")[[1L]]
      list(
        study_id = meta$study_id,
        aligner = meta$pipeline$aligner,
        qc_tab = table(cd$condition, cd$qc_pass),
        biotypes = table(biotype)
      )
    }
  ),

  lm_model = list(
    file = "03_lm_model.rds",
    label = "03_lm_model (registry)",
    base = function(f) {
      fit <- readRDS(f)
      list(
        call = fit$call,
        coefficients = fit$coefficients,
        rank = fit$rank,
        df.residual = fit$df.residual
      )
    },
    rdsi_extract = function(idx) {
      list(
        call = rdsi_extract_objs(idx, "/call")[[1L]],
        coefficients = rdsi_extract_objs(idx, "/coefficients")[[1L]],
        rank = rdsi_extract_objs(idx, "/rank")[[1L]],
        df.residual = rdsi_extract_objs(idx, "/df.residual")[[1L]]
      )
    }
  ),

  sim_archive = list(
    file = "04_sim_archive.rds",
    label = "04_sim_archive (best run)",
    base = function(f) {
      runs <- readRDS(f)
      conv <- vapply(runs, function(r) !is.null(r$converged), logical(1L))
      conv_runs <- runs[conv]
      rmses <- vapply(conv_runs, function(r) r$metrics$rmse, numeric(1L))
      best_i <- which.min(rmses)
      best_name <- names(conv_runs)[best_i]
      best_draws <- conv_runs[[best_i]]$draws
      list(
        n_converged = length(conv_runs),
        best_rmse = rmses[[best_i]],
        best_lr = conv_runs[[best_i]]$params$lr,
        draws_dim = dim(best_draws),
        draws_mean = mean(best_draws)
      )
    },
    rdsi_extract = function(idx) {
      metrics <- rdsi_extract_objs(idx, "/*[converged]/metrics")
      params <- rdsi_extract_objs(idx, "/*[converged]/params")
      rmses <- vapply(metrics, function(m) m$rmse, numeric(1L))
      best_i <- which.min(rmses)
      # Retrieve only the winning converged run's draws
      all_names <- rdsi_extract_objs(idx, "/@names")[[1L]]
      conv_seeds <- vapply(params, function(p) p$seed, integer(1L))
      best_run_idx <- conv_seeds[best_i] - 40400L
      best_draws <- rdsi_extract_objs(idx, sprintf("/%s/draws", all_names[best_run_idx]))[[1L]]
      list(
        n_converged = length(metrics),
        best_rmse = rmses[[best_i]],
        best_lr = params[[best_i]]$lr,
        draws_dim = dim(best_draws),
        draws_mean = mean(best_draws)
      )
    }
  ),

  string_heavy = list(
    file = "05_string_heavy.rds",
    label = "05_string_heavy (QA+scores)",
    base = function(f) {
      obj <- readRDS(f)
      list(
        schema = obj$metadata$schema_version,
        mean_score = obj$summary$mean_score,
        pct_above_120 = mean(obj$scores > 120)
      )
    },
    rdsi_extract = function(idx) {
      meta <- rdsi_extract_objs(idx, "/metadata")[[1L]]
      summ <- rdsi_extract_objs(idx, "/summary")[[1L]]
      scores <- rdsi_extract_objs(idx, "/scores")[[1L]]
      list(
        schema = meta$schema_version,
        mean_score = summ$mean_score,
        pct_above_120 = mean(scores > 120)
      )
    }
  )
)

args <- commandArgs(trailingOnly = TRUE)

# Subprocess worker mode for isolated peak RSS + cold-R-session timing
if (length(args) >= 4L && identical(args[1L], "--single")) {
  case_id <- args[2L]
  mode <- args[3L]
  data_dir <- args[4L]
  cs <- cases[[case_id]]
  fpath <- file.path(data_dir, cs$file)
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

file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
this_script <- if (length(file_arg) >= 1L) sub("^--file=", "", file_arg[1L]) else "inst/bench/profile_all.R"

measure_subprocess <- function(case_id, mode) {
  is_mac <- Sys.info()[["sysname"]] == "Darwin"
  time_flag <- if (is_mac) "-l" else "-v"
  out <- system2(
    "/usr/bin/time",
    c(time_flag, "Rscript", this_script, "--single", case_id, mode, data_dir),
    stdout = TRUE, stderr = TRUE
  )
  rss_mb <- NA_real_
  if (is_mac) {
    m <- grep("maximum resident set size", out, value = TRUE)
    if (length(m) >= 1L) {
      bytes <- as.numeric(sub("^\\s*([0-9]+).*", "\\1", m[1L]))
      rss_mb <- bytes / (1024^2)
    }
  } else {
    m <- grep("Maximum resident set size", out, value = TRUE)
    if (length(m) >= 1L) {
      kb <- as.numeric(sub(".*:\\s*([0-9]+).*", "\\1", m[1L]))
      rss_mb <- kb / 1024
    }
  }
  list(out = out, rss_mb = rss_mb)
}

rows <- list()
for (cid in names(cases)) {
  cs <- cases[[cid]]
  fpath <- file.path(data_dir, cs$file)
  if (!file.exists(fpath)) {
    stop("Missing benchmark file: ", fpath, " (run Rscript inst/bench/gen_all.R first)")
  }

  # 1. Exact correctness check
  res_base <- cs$base(fpath)
  idx <- indexRDS(fpath)
  res_rdsi <- cs$rdsi_extract(idx)
  if (!identical(res_base, res_rdsi)) {
    stop("Result mismatch on case ", cid, "!")
  }

  # 2. Isolated subprocess timings + peak RSS (median of n_reps)
  base_t <- numeric(n_reps)
  idx_t <- numeric(n_reps)
  ext_t <- numeric(n_reps)
  tot_t <- numeric(n_reps)
  base_rss <- numeric(n_reps)
  rdsi_rss <- numeric(n_reps)

  for (r in seq_len(n_reps)) {
    b <- measure_subprocess(cid, "base")
    base_rss[r] <- b$rss_mb
    el <- grep("^ELAPSED=", b$out, value = TRUE)
    base_t[r] <- as.numeric(sub("^ELAPSED=", "", el[1L]))

    x <- measure_subprocess(cid, "rdsi")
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

  rows[[cid]] <- data.frame(
    case = cs$label,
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

res_df <- do.call(rbind, rows)
rownames(res_df) <- NULL
cat("\n=== indexrds vs readRDS end-to-end profile (median of", n_reps, "fresh R subprocesses) ===\n")
print(res_df, row.names = FALSE, right = TRUE)

# --- Empirical Crossover Sweep ---
run_crossover_sweep <- function(label, fpath, paths, ks, n_reps) {
  file_bytes <- file.info(fpath)$size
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
    pct_b <- 100 * cum_bytes[k] / file_bytes
    data.frame(
      k = k,
      pct_bytes = round(pct_b, 1),
      ext_s = round(ext_s, 4),
      tot_s = round(tot_s, 4),
      base_s = round(base_s, 4),
      ratio_tot_base = round(tot_s / base_s, 2),
      stringsAsFactors = FALSE
    )
  })
  sw <- do.call(rbind, sweep_rows)

  # Linear interpolation of crossover where tot_s == base_s
  cross_idx <- which(sw$tot_s >= base_s)
  if (length(cross_idx) == 0L) {
    cross_msg <- sprintf("Never crossed (even at k=%d / %.1f%% bytes, tot_s=%.4fs < base_s=%.4fs)",
                         max(sw$k), max(sw$pct_bytes), sw$tot_s[nrow(sw)], base_s)
  } else if (cross_idx[1L] == 1L) {
    cross_msg <- sprintf("Crossed at or before k=%d (%.1f%% bytes)", sw$k[1L], sw$pct_bytes[1L])
  } else {
    hi <- cross_idx[1L]
    lo <- hi - 1L
    frac <- (base_s - sw$tot_s[lo]) / (sw$tot_s[hi] - sw$tot_s[lo])
    k_star <- sw$k[lo] + frac * (sw$k[hi] - sw$k[lo])
    pct_star <- sw$pct_bytes[lo] + frac * (sw$pct_bytes[hi] - sw$pct_bytes[lo])
    cross_msg <- sprintf("Inflection point: ~%.1f reads (~%.1f%% of file bytes)", k_star, pct_star)
  }

  cat(sprintf("\n=== Crossover sweep: %s (base=%.4fs, index=%.4fs) ===\n", label, base_s, idx_s))
  print(sw, row.names = FALSE, right = TRUE)
  cat(cross_msg, "\n")
}

# Sweep A: 01_wide_df.rds (60 columns; 1..59 numeric/factor/logical, 60 adds 500k STRSXP)
f_df <- file.path(data_dir, "01_wide_df.rds")
idx_df <- indexRDS(f_df)
df_cols <- rdsi_extract_objs(idx_df, "/@names")[[1L]]
run_crossover_sweep(
  "01_wide_df.rds (60 columns, col 60 = 500k STRSXP)",
  f_df,
  paste0("/", df_cols),
  c(1L, 5L, 10L, 20L, 30L, 45L, 59L, 60L),
  n_reps
)

# Sweep B: 04_sim_archive.rds (100 runs)
f_sim <- file.path(data_dir, "04_sim_archive.rds")
idx_sim <- indexRDS(f_sim)
sim_runs <- rdsi_extract_objs(idx_sim, "/@names")[[1L]]
run_crossover_sweep(
  "04_sim_archive.rds (100 simulation runs)",
  f_sim,
  paste0("/", sim_runs),
  c(1L, 5L, 10L, 25L, 50L, 75L, 100L),
  n_reps
)
