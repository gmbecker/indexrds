# Shared benchmark case definitions and subprocess helpers.
# Sourced by inst/bench/profile_all.R and inst/bench/profile_zran_span.R.

# Define the 5 realistic workflows (both readRDS baseline and indexrds equivalents)
cases <- list(
  wide_df = list(
    file = "01_wide_df.rds",
    label = "01_wide_df (arm summary)",
    base_obj = function(df) {
      nms <- names(df)
      stopifnot(all(c("arm", "lab_01", "lab_15") %in% nms))
      list(
        n_cols = length(nms),
        lab_01 = tapply(df$lab_01, df$arm, mean),
        lab_15 = tapply(df$lab_15, df$arm, sd)
      )
    },
    base = function(f) cases$wide_df$base_obj(readRDS(f)),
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
    base_obj = function(se) {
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
    base = function(f) cases$s4_genomics$base_obj(readRDS(f)),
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
    base_obj = function(fit) {
      list(
        call = fit$call,
        coefficients = fit$coefficients,
        rank = fit$rank,
        df.residual = fit$df.residual
      )
    },
    base = function(f) cases$lm_model$base_obj(readRDS(f)),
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
    base_obj = function(runs) {
      conv <- vapply(runs, function(r) !is.null(r$converged), logical(1L))
      conv_runs <- runs[conv]
      rmses <- vapply(conv_runs, function(r) r$metrics$rmse, numeric(1L))
      best_i <- which.min(rmses)
      best_draws <- conv_runs[[best_i]]$draws
      list(
        n_converged = length(conv_runs),
        best_rmse = rmses[[best_i]],
        best_lr = conv_runs[[best_i]]$params$lr,
        draws_dim = dim(best_draws),
        draws_mean = mean(best_draws)
      )
    },
    base = function(f) cases$sim_archive$base_obj(readRDS(f)),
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
    base_obj = function(obj) {
      list(
        schema = obj$metadata$schema_version,
        mean_score = obj$summary$mean_score,
        pct_above_120 = mean(obj$scores > 120)
      )
    },
    base = function(f) cases$string_heavy$base_obj(readRDS(f)),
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

storage_file <- function(cs, storage) {
  if (identical(storage, "zran")) {
    return(sub("\\.rds$", "_gz.rds", cs$file))
  }
  if (identical(storage, "bgzf")) {
    return(sub("\\.rds$", "_bgzf.rds", cs$file))
  }
  if (identical(storage, "bzip2")) {
    return(sub("\\.rds$", "_bz2.rds", cs$file))
  }
  if (identical(storage, "xz")) {
    return(sub("\\.rds$", "_xz.rds", cs$file))
  }
  if (identical(storage, "blockxz")) {
    return(sub("\\.rds$", "_blockxz.rds", cs$file))
  }
  cs$file
}

run_timed_rscript <- function(script_path, script_args) {
  is_mac <- Sys.info()[["sysname"]] == "Darwin"
  time_flag <- if (is_mac) "-l" else "-v"
  out <- system2(
    "/usr/bin/time",
    c(time_flag, "Rscript", "--vanilla", script_path, script_args),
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
