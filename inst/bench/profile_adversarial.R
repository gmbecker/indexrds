#!/usr/bin/env Rscript
# Adversarial churn profiling harness for indexrds.
# Exercises realistic-but-naive workflows that actively thrash the 4-slot block
# LRU cache, the 8-handle active_stream rotating pool, and cross-call sweeps.
#
# Usage:
#   Rscript inst/bench/profile_adversarial.R [data_dir] [out_dir] [n_reps] [scales_csv] [formats_csv]
#
# Defaults:
#   data_dir    = "bench_data"
#   out_dir     = "inst/bench/results"
#   n_reps      = 3
#   scales_csv  = "0.01,0.50,1.00"
#   formats_csv = "raw,zran,bgzf,bzip2,blockxz"
#
# Outputs (leading # comment line + exact same TSV schema as timings.tsv):
#   <out_dir>/adversarial_run_meta.tsv
#   <out_dir>/adversarial_timings.tsv
#
# Resumable: completed (case, scale, format) cells already in adversarial_timings.tsv are skipped.

library(indexrds)

ALL_FORMATS <- c("raw", "zran", "bgzf", "bzip2", "xz", "blockxz")
CASE_STEMS <- c(
  wide_df     = "01_wide_df",
  sim_archive = "04_sim_archive",
  shard_pool  = "01_wide_df"
)

format_suffix <- function(fmt) {
  switch(fmt,
    raw     = ".rds",
    zran    = "_gz.rds",
    bgzf    = "_bgzf.rds",
    bzip2   = "_bz2.rds",
    xz      = "_xz.rds",
    blockxz = "_blockxz.rds",
    stop("Unknown format: ", fmt)
  )
}

fixture_path <- function(data_dir, case_id, scale_str, fmt) {
  stem <- CASE_STEMS[[case_id]]
  file.path(data_dir, paste0(stem, "_scale_", scale_str, format_suffix(fmt)))
}

format_dur <- function(sec) {
  if (sec < 60) return(sprintf("%.1fs", sec))
  mins <- as.integer(sec %/% 60)
  rem <- sec - mins * 60
  if (mins < 60L) return(sprintf("%dm %04.1fs", mins, rem))
  hrs <- as.integer(mins %/% 60L)
  mins <- mins %% 60L
  sprintf("%dh %02dm %02ds", hrs, mins, as.integer(round(rem)))
}

make_row <- function(case_id, scale_num, fmt, op, rep, elapsed_s,
                     position = NA_character_, slice_n = NA_integer_,
                     slice_start = NA_integer_, rss_mb = NA_real_,
                     target_bytes = NA_real_, n_matches = NA_integer_) {
  data.frame(
    case         = case_id,
    scale        = scale_num,
    format       = fmt,
    op           = op,
    position     = position,
    slice_n      = as.integer(slice_n),
    slice_start  = as.integer(slice_start),
    rep          = as.integer(rep),
    elapsed_s    = round(elapsed_s, 6),
    rss_mb       = round(rss_mb, 2),
    target_bytes = target_bytes,
    n_matches    = as.integer(n_matches),
    stringsAsFactors = FALSE
  )
}

## Deterministic scattered row order (alternates front/back/mid across 25 rows)
scattered_rows <- function(n_rows, k = 25L) {
  pts <- unique(as.integer(round(seq(1, n_rows, length.out = k))))
  m <- length(pts)
  ord <- integer(m)
  lo <- 1L
  hi <- m
  pos <- 1L
  while (lo <= hi) {
    ord[pos] <- pts[lo]
    pos <- pos + 1L
    lo <- lo + 1L
    if (lo <= hi) {
      ord[pos] <- pts[hi]
      pos <- pos + 1L
      hi <- hi - 1L
    }
  }
  ord
}

## -------------------------------------------------------------------------
## CLI arguments
## -------------------------------------------------------------------------
args <- commandArgs(trailingOnly = TRUE)
data_dir    <- "bench_data"
out_dir     <- "inst/bench/results"
n_reps      <- 3L
scales_csv  <- "0.01,0.50,1.00"
formats_csv <- "raw,zran,bgzf,bzip2,blockxz"

if (length(args) >= 1L && nzchar(args[1L])) data_dir <- args[1L]
if (length(args) >= 2L && nzchar(args[2L])) out_dir <- args[2L]
if (length(args) >= 3L && nzchar(args[3L])) n_reps <- as.integer(args[3L])
if (length(args) >= 4L && nzchar(args[4L])) scales_csv <- args[4L]
if (length(args) >= 5L && nzchar(args[5L])) formats_csv <- args[5L]

formats <- strsplit(formats_csv, ",", fixed = TRUE)[[1L]]
stopifnot(all(formats %in% ALL_FORMATS))
scale_strs <- vapply(
  as.numeric(strsplit(scales_csv, ",", fixed = TRUE)[[1L]]),
  function(x) sprintf("%.2f", x),
  character(1L)
)

dir.create(out_dir, recursive = TRUE, showWarnings = FALSE)
meta_tsv    <- file.path(out_dir, "adversarial_run_meta.tsv")
timings_tsv <- file.path(out_dir, "adversarial_timings.tsv")

git_sha <- tryCatch(
  trimws(system2("git", c("rev-parse", "--short", "HEAD"), stdout = TRUE, stderr = FALSE)[1L]),
  error = function(e) "unknown"
)
if (length(git_sha) == 0L || is.na(git_sha) || !nzchar(git_sha)) git_sha <- "unknown"
run_ts <- format(Sys.time(), "%Y-%m-%dT%H:%M:%S%z")
tsv_comment <- sprintf("# timestamp=%s\tcommit=%s", run_ts, git_sha)

append_tsv <- function(path, df) {
  if (!file.exists(path)) {
    writeLines(c(tsv_comment, paste(names(df), collapse = "\t")), path)
  }
  write.table(df, file = path, sep = "\t", quote = FALSE,
              row.names = FALSE, col.names = FALSE, append = TRUE)
}

meta_df <- data.frame(
  timestamp = run_ts,
  git_sha   = git_sha,
  r_version = paste(R.version$major, R.version$minor, sep = "."),
  os        = Sys.info()[["sysname"]],
  arch      = Sys.info()[["machine"]],
  n_reps    = n_reps,
  data_dir  = data_dir,
  stringsAsFactors = FALSE
)
append_tsv(meta_tsv, meta_df)

done_cells <- character(0)
if (file.exists(timings_tsv)) {
  prev <- tryCatch(
    read.table(timings_tsv, header = TRUE, sep = "\t", comment.char = "#",
               stringsAsFactors = FALSE),
    error = function(e) NULL
  )
  if (!is.null(prev) && nrow(prev) > 0L) {
    done_cells <- unique(paste(prev$case, sprintf("%.2f", as.numeric(prev$scale)),
                               prev$format, sep = "|"))
  }
}

ADV_CASES <- c("wide_df", "sim_archive", "shard_pool")
total_cells <- length(scale_strs) * length(ADV_CASES) * length(formats)
cell_i <- 0L
run_t0 <- proc.time()[["elapsed"]]

cat(sprintf("Adversarial profiling scales=[%s], formats=[%s], n_reps=%d (%d cells) -> %s\n",
            paste(scale_strs, collapse = ","), paste(formats, collapse = ","),
            n_reps, total_cells, out_dir))
flush.console()

for (scale_str in scale_strs) {
  scale_num <- as.numeric(scale_str)

  ## =====================================================================
  ## Case 1: wide_df (scattered single-row df_slice + 10-col chunked RR)
  ## =====================================================================
  raw_wdf <- fixture_path(data_dir, "wide_df", scale_str, "raw")
  if (file.exists(raw_wdf)) {
    raw_idx <- indexRDS(raw_wdf)
    n_rows <- length(rdsi_extract_objs(raw_idx, "/patient_id")[[1L]])
    all_cols <- rdsi_extract_objs(raw_idx, "/@names")[[1L]]
    cols_10 <- paste0("/", all_cols[seq_len(min(10L, length(all_cols)))])
    cols_10_names <- all_cols[seq_len(min(10L, length(all_cols)))]
    s_rows <- scattered_rows(n_rows, 25L)
    chunk_n <- 100L
    n_chunks <- min(20L, max(1L, as.integer(n_rows %/% chunk_n)))
    chunk_base <- max(1L, as.integer((n_rows - n_chunks * chunk_n) %/% 2L) + 1L)
    chunk_starts <- chunk_base + (seq_len(n_chunks) - 1L) * chunk_n
    close(raw_idx)

    ## in_memory baseline once per scale
    inm_key <- paste("wide_df", scale_str, "in_memory", sep = "|")
    if (!(inm_key %in% done_cells)) {
      obj <- readRDS(raw_wdf)
      rows_out <- list()
      for (r in seq_len(n_reps)) {
        t0 <- proc.time()[["elapsed"]]
        res1 <- lapply(s_rows, function(ri) obj[ri, , drop = FALSE])
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "wide_df", scale_num, "in_memory", "adv_scattered_df_rows", r, t1 - t0,
          position = "scattered", slice_n = 1L, n_matches = length(s_rows)
        )

        t0 <- proc.time()[["elapsed"]]
        for (cs in chunk_starts) {
          idx_seq <- seq.int(cs, length.out = chunk_n)
          res2 <- lapply(cols_10_names, function(cn) obj[[cn]][idx_seq])
        }
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "wide_df", scale_num, "in_memory", "adv_chunked_10col_rr", r, t1 - t0,
          position = "mid", slice_n = chunk_n, slice_start = chunk_base,
          n_matches = n_chunks * length(cols_10_names)
        )
      }
      rm(obj)
      gc(FALSE)
      append_tsv(timings_tsv, do.call(rbind, rows_out))
    }

    for (fmt in formats) {
      cell_i <- cell_i + 1L
      ck <- paste("wide_df", scale_str, fmt, sep = "|")
      fpath <- fixture_path(data_dir, "wide_df", scale_str, fmt)
      if (ck %in% done_cells || !file.exists(fpath)) next
      cat(sprintf("[%d/%d] Adversarial wide_df | scale=%s | format=%s [total %s] ...\n",
                  cell_i, total_cells, scale_str, fmt,
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
      cell_t0 <- proc.time()[["elapsed"]]

      idx <- indexRDS(fpath)
      rows_out <- list()
      for (r in seq_len(n_reps)) {
        close(idx)
        t0 <- proc.time()[["elapsed"]]
        res1 <- lapply(s_rows, function(ri) rdsi_extract_df_slice(idx, "/", ri, 1L))
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "wide_df", scale_num, fmt, "adv_scattered_df_rows", r, t1 - t0,
          position = "scattered", slice_n = 1L, n_matches = length(s_rows)
        )

        close(idx)
        t0 <- proc.time()[["elapsed"]]
        for (cs in chunk_starts) {
          res2 <- lapply(cols_10, function(col) rdsi_extract_slice(idx, col, cs, chunk_n))
        }
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "wide_df", scale_num, fmt, "adv_chunked_10col_rr", r, t1 - t0,
          position = "mid", slice_n = chunk_n, slice_start = chunk_base,
          n_matches = n_chunks * length(cols_10)
        )
      }
      close(idx)
      append_tsv(timings_tsv, do.call(rbind, rows_out))
      cat(sprintf("[%d/%d] Done wide_df|%s|%s (cell %s | total %s)\n",
                  cell_i, total_cells, scale_str, fmt,
                  format_dur(proc.time()[["elapsed"]] - cell_t0),
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
    }
  } else {
    cell_i <- cell_i + length(formats)
  }

  ## =====================================================================
  ## Case 2: sim_archive (per-field multi-pass sweep vs batched alternation)
  ## =====================================================================
  raw_sim <- fixture_path(data_dir, "sim_archive", scale_str, "raw")
  sim_fields <- c("metrics", "params", "converged")
  sim_batched_path <- paste0("/*/(", paste(sim_fields, collapse = "|"), ")")

  if (file.exists(raw_sim)) {
    inm_key <- paste("sim_archive", scale_str, "in_memory", sep = "|")
    if (!(inm_key %in% done_cells)) {
      obj <- readRDS(raw_sim)
      rows_out <- list()
      for (r in seq_len(n_reps)) {
        t0 <- proc.time()[["elapsed"]]
        res1 <- lapply(sim_fields, function(fld) lapply(obj, function(run) run[[fld]]))
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "sim_archive", scale_num, "in_memory", "adv_per_field_sweep", r, t1 - t0,
          n_matches = length(obj) * length(sim_fields)
        )
      }
      rm(obj)
      gc(FALSE)
      append_tsv(timings_tsv, do.call(rbind, rows_out))
    }

    for (fmt in formats) {
      cell_i <- cell_i + 1L
      ck <- paste("sim_archive", scale_str, fmt, sep = "|")
      fpath <- fixture_path(data_dir, "sim_archive", scale_str, fmt)
      if (ck %in% done_cells || !file.exists(fpath)) next
      cat(sprintf("[%d/%d] Adversarial sim_archive | scale=%s | format=%s [total %s] ...\n",
                  cell_i, total_cells, scale_str, fmt,
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
      cell_t0 <- proc.time()[["elapsed"]]

      idx <- indexRDS(fpath)
      rows_out <- list()
      for (r in seq_len(n_reps)) {
        close(idx)
        t0 <- proc.time()[["elapsed"]]
        res1 <- lapply(sim_fields, function(fld) rdsi_extract_objs(idx, paste0("/*/", fld)))
        t1 <- proc.time()[["elapsed"]]
        n_m1 <- sum(vapply(res1, length, integer(1L)))
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "sim_archive", scale_num, fmt, "adv_per_field_sweep", r, t1 - t0,
          n_matches = n_m1
        )

        close(idx)
        t0 <- proc.time()[["elapsed"]]
        res2 <- rdsi_extract_objs(idx, sim_batched_path)
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "sim_archive", scale_num, fmt, "adv_per_field_batched", r, t1 - t0,
          n_matches = length(res2)
        )
      }
      close(idx)
      append_tsv(timings_tsv, do.call(rbind, rows_out))
      cat(sprintf("[%d/%d] Done sim_archive|%s|%s (cell %s | total %s)\n",
                  cell_i, total_cells, scale_str, fmt,
                  format_dur(proc.time()[["elapsed"]] - cell_t0),
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
    }
  } else {
    cell_i <- cell_i + length(formats)
  }

  ## =====================================================================
  ## Case 3: shard_pool (12 open indexRDS handles > 8-handle pool cap)
  ## Round-robin across 12 handles (100% pool thrash) vs per-shard batched
  ## =====================================================================
  n_shards <- 12L
  n_rounds <- 5L
  if (file.exists(raw_wdf)) {
    raw_idx <- indexRDS(raw_wdf)
    n_rows <- length(rdsi_extract_objs(raw_idx, "/patient_id")[[1L]])
    mid_start <- max(1L, as.integer((n_rows - 100L) %/% 2L) + 1L)
    close(raw_idx)

    for (fmt in formats) {
      cell_i <- cell_i + 1L
      ck <- paste("shard_pool", scale_str, fmt, sep = "|")
      fpath <- fixture_path(data_dir, "shard_pool", scale_str, fmt)
      if (ck %in% done_cells || !file.exists(fpath)) next
      cat(sprintf("[%d/%d] Adversarial shard_pool | scale=%s | format=%s [total %s] ...\n",
                  cell_i, total_cells, scale_str, fmt,
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
      cell_t0 <- proc.time()[["elapsed"]]

      shard_dir <- tempfile("rdsi_shards_")
      dir.create(shard_dir)
      abs_fpath <- normalizePath(fpath, mustWork = TRUE)
      shard_links <- file.path(shard_dir, sprintf("shard_%02d%s", seq_len(n_shards), format_suffix(fmt)))
      for (k in seq_len(n_shards)) {
        file.symlink(abs_fpath, shard_links[k])
      }
      base_rdsi <- tempfile(fileext = ".rdsi")
      base_idx <- indexRDS(abs_fpath)
      rdsi_save_index(base_idx, base_rdsi)
      close(base_idx)
      idxs <- lapply(shard_links, function(sl) rdsi_load_index(file = sl, index_file = base_rdsi, check_freshness = FALSE))

      rows_out <- list()
      for (r in seq_len(n_reps)) {
        for (k in seq_len(n_shards)) close(idxs[[k]])
        t0 <- proc.time()[["elapsed"]]
        for (rd in seq_len(n_rounds)) {
          st <- mid_start + (rd - 1L) * 100L
          for (k in seq_len(n_shards)) {
            res <- rdsi_extract_slice(idxs[[k]], "/lab_15", st, 100L)
          }
        }
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "shard_pool", scale_num, fmt, "adv_shard_round_robin", r, t1 - t0,
          position = "mid", slice_n = 100L, slice_start = mid_start,
          n_matches = n_shards * n_rounds
        )

        for (k in seq_len(n_shards)) close(idxs[[k]])
        t0 <- proc.time()[["elapsed"]]
        for (k in seq_len(n_shards)) {
          for (rd in seq_len(n_rounds)) {
            st <- mid_start + (rd - 1L) * 100L
            res <- rdsi_extract_slice(idxs[[k]], "/lab_15", st, 100L)
          }
        }
        t1 <- proc.time()[["elapsed"]]
        rows_out[[length(rows_out) + 1L]] <- make_row(
          "shard_pool", scale_num, fmt, "adv_shard_batched", r, t1 - t0,
          position = "mid", slice_n = 100L, slice_start = mid_start,
          n_matches = n_shards * n_rounds
        )
      }
      for (k in seq_len(n_shards)) close(idxs[[k]])
      unlink(base_rdsi)
      unlink(shard_dir, recursive = TRUE)

      append_tsv(timings_tsv, do.call(rbind, rows_out))
      cat(sprintf("[%d/%d] Done shard_pool|%s|%s (cell %s | total %s)\n",
                  cell_i, total_cells, scale_str, fmt,
                  format_dur(proc.time()[["elapsed"]] - cell_t0),
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
    }
  } else {
    cell_i <- cell_i + length(formats)
  }
}

cat(sprintf("\nAdversarial profiling complete in %s. Results in:\n  %s\n  %s\n",
            format_dur(proc.time()[["elapsed"]] - run_t0), meta_tsv, timings_tsv))
