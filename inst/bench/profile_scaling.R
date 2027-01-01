#!/usr/bin/env Rscript
# Comprehensive, resumable scaling & codec profiling harness for indexrds.
#
# Usage:
#   Rscript inst/bench/profile_scaling.R [data_dir] [out_dir] [n_reps] [scales_csv] [formats_csv]
#
# Defaults:
#   data_dir    = "bench_data"
#   out_dir     = "inst/bench/results"
#   n_reps      = 3
#   scales_csv  = auto-discovered from *_scale_*.rds in data_dir (e.g. "0.01,0.25,0.50,1.00,2.00")
#   formats_csv = "raw,zran,bgzf,bzip2,xz,blockxz"
#
# Outputs (plain-header TSVs directly readable with read.table(..., header=TRUE, sep="\t")):
#   <out_dir>/run_meta.tsv
#   <out_dir>/fixtures.tsv
#   <out_dir>/timings.tsv
#
# Resumable: completed (case, scale, format) cells already in timings.tsv are skipped.

library(indexrds)

file_arg <- grep("^--file=", commandArgs(FALSE), value = TRUE)
this_script <- "inst/bench/profile_scaling.R"
if (length(file_arg) >= 1L) {
  this_script <- sub("^--file=", "", file_arg[1L])
}
source(file.path(dirname(this_script), "bench_cases.R"))

ALL_FORMATS <- c("raw", "zran", "bgzf", "bzip2", "xz", "blockxz")
CASE_STEMS <- c(
  wide_df      = "01_wide_df",
  s4_genomics  = "02_s4_genomics",
  lm_model     = "03_lm_model",
  sim_archive  = "04_sim_archive",
  string_heavy = "05_string_heavy"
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

serialized_nbytes <- function(x) {
  as.numeric(length(serialize(x, NULL, xdr = TRUE)))
}

slice_positions <- function(total_len, width) {
  n <- min(as.integer(width), as.integer(total_len))
  if (n < 1L) return(NULL)
  mid_start <- max(1L, as.integer((total_len - n) %/% 2L) + 1L)
  back_start <- max(1L, as.integer(total_len - n + 1L))
  list(
    front = list(start = 1L,         n = n),
    mid   = list(start = mid_start,  n = n),
    back  = list(start = back_start, n = n)
  )
}

case_targets <- function(case_id, idx) {
  if (case_id == "wide_df") {
    n_rows <- length(rdsi_extract_objs(idx, "/patient_id")[[1L]])
    return(list(
      subobjs   = c(front = "/patient_id", mid = "/lab_15", back = "/notes_code"),
      vec_slice = list(path = "/lab_15", len = n_rows),
      str_slice = list(path = "/notes_code", len = n_rows),
      df_slice  = list(path = "/", len = n_rows),
      multi_or  = "/flag_04|/patient_id|/score_20|/arm|/lab_30|/site",
      easy_path = "/lab_15",
      hard_path = "//*[@@type = 'INTSXP'][@levels]/.."
    ))
  }
  if (case_id == "s4_genomics") {
    meta <- rdsi_extract_objs(idx, "/@metadata")[[1L]]
    n_genes <- as.integer(meta$n_genes)
    n_samples <- as.integer(meta$n_samples)
    return(list(
      subobjs   = c(front = "/@assays/counts", mid = "/@colData", back = "/@metadata"),
      vec_slice = list(path = "/@assays/logcounts", len = n_genes * n_samples),
      str_slice = NULL,
      df_slice  = list(path = "/@rowData", len = n_genes),
      multi_or  = "/@metadata/n_samples|/@colData/sample_id|/@rowData/biotype|/@metadata/pipeline/aligner|/@colData/qc_pass|/@rowData/chr",
      easy_path = "/@metadata/pipeline/aligner",
      hard_path = "//@rowData/*[@levels]/.."
    ))
  }
  if (case_id == "lm_model") {
    n_rows <- length(rdsi_extract_objs(idx, "/residuals")[[1L]])
    return(list(
      subobjs   = c(front = "/coefficients", mid = "/qr/qr", back = "/model/y"),
      vec_slice = list(path = "/residuals", len = n_rows),
      str_slice = NULL,
      df_slice  = list(path = "/model", len = n_rows),
      multi_or  = "/model/@names|/coefficients|/qr/pivot|/rank|/df.residual|/call",
      easy_path = "/qr/pivot",
      hard_path = "//*[@@type = 'REALSXP'][@names]/.."
    ))
  }
  if (case_id == "sim_archive") {
    nms <- rdsi_extract_objs(idx, "/@names")[[1L]]
    nr <- length(nms)
    mid_nm <- nms[[max(1L, nr %/% 2L)]]
    mid_draws <- rdsi_extract_objs(idx, paste0("/", mid_nm, "/draws"))[[1L]]
    alt_idxs <- unique(c(nr, 1L, max(1L, nr - 1L), min(nr, 2L),
                         max(1L, nr - 2L), min(nr, 3L), max(1L, nr - 3L), min(nr, 4L)))
    return(list(
      subobjs   = c(front = paste0("/", nms[[1L]], "/draws"),
                    mid   = paste0("/", mid_nm, "/draws"),
                    back  = paste0("/", nms[[nr]], "/draws")),
      vec_slice = list(path = paste0("/", mid_nm, "/draws"), len = length(mid_draws)),
      str_slice = NULL,
      df_slice  = NULL,
      multi_or  = paste(sprintf("/%s/metrics", nms[alt_idxs]), collapse = "|"),
      easy_path = paste0("/", nms[[1L]], "/metrics/rmse"),
      hard_path = "//*[converged]/metrics/.."
    ))
  }
  if (case_id == "string_heavy") {
    summ <- rdsi_extract_objs(idx, "/summary")[[1L]]
    n_rec <- as.integer(summ$n_records)
    return(list(
      subobjs   = c(front = "/barcodes", mid = "/scores", back = "/metadata"),
      vec_slice = list(path = "/scores", len = n_rec),
      str_slice = list(path = "/barcodes", len = n_rec),
      df_slice  = NULL,
      multi_or  = "/metadata|/summary/quantiles|/scores|/metadata/schema_version",
      easy_path = "/summary/quantiles",
      hard_path = "//*[@@type = 'REALSXP'][@names]/.."
    ))
  }
  stop("Unknown case_id: ", case_id)
}

inmem_targets <- function(case_id, x) {
  if (case_id == "wide_df") {
    n_rows <- nrow(x)
    return(list(
      subobjs = list(
        front = function(o) o$patient_id,
        mid   = function(o) o$lab_15,
        back  = function(o) o$notes_code
      ),
      vec_slice = list(get = function(o) o$lab_15, len = n_rows),
      str_slice = list(get = function(o) o$notes_code, len = n_rows),
      df_slice  = list(get = function(o) o, len = n_rows),
      multi_or  = function(o) list(o$flag_04, o$patient_id, o$score_20, o$arm, o$lab_30, o$site)
    ))
  }
  if (case_id == "s4_genomics") {
    meta <- attr(x, "metadata")
    n_genes <- as.integer(meta$n_genes)
    n_samples <- as.integer(meta$n_samples)
    return(list(
      subobjs = list(
        front = function(o) attr(o, "assays")$counts,
        mid   = function(o) attr(o, "colData"),
        back  = function(o) attr(o, "metadata")
      ),
      vec_slice = list(get = function(o) attr(o, "assays")$logcounts, len = n_genes * n_samples),
      str_slice = NULL,
      df_slice  = list(get = function(o) attr(o, "rowData"), len = n_genes),
      multi_or  = function(o) list(attr(o, "metadata")$n_samples, attr(o, "colData")$sample_id,
                                   attr(o, "rowData")$biotype, attr(o, "metadata")$pipeline$aligner,
                                   attr(o, "colData")$qc_pass, attr(o, "rowData")$chr)
    ))
  }
  if (case_id == "lm_model") {
    n_rows <- length(x$residuals)
    return(list(
      subobjs = list(
        front = function(o) o$coefficients,
        mid   = function(o) o$qr$qr,
        back  = function(o) o$model$y
      ),
      vec_slice = list(get = function(o) o$residuals, len = n_rows),
      str_slice = NULL,
      df_slice  = list(get = function(o) o$model, len = n_rows),
      multi_or  = function(o) list(names(o$model), o$coefficients, o$qr$pivot, o$rank, o$df.residual, o$call)
    ))
  }
  if (case_id == "sim_archive") {
    nr <- length(x)
    mid_i <- max(1L, nr %/% 2L)
    alt_idxs <- unique(c(nr, 1L, max(1L, nr - 1L), min(nr, 2L),
                         max(1L, nr - 2L), min(nr, 3L), max(1L, nr - 3L), min(nr, 4L)))
    return(list(
      subobjs = list(
        front = function(o) o[[1L]]$draws,
        mid   = function(o) o[[mid_i]]$draws,
        back  = function(o) o[[nr]]$draws
      ),
      vec_slice = list(get = function(o) o[[mid_i]]$draws, len = length(x[[mid_i]]$draws)),
      str_slice = NULL,
      df_slice  = NULL,
      multi_or  = function(o) lapply(alt_idxs, function(k) o[[k]]$metrics)
    ))
  }
  if (case_id == "string_heavy") {
    n_rec <- as.integer(x$summary$n_records)
    return(list(
      subobjs = list(
        front = function(o) o$barcodes,
        mid   = function(o) o$scores,
        back  = function(o) o$metadata
      ),
      vec_slice = list(get = function(o) o$scores, len = n_rec),
      str_slice = list(get = function(o) o$barcodes, len = n_rec),
      df_slice  = NULL,
      multi_or  = function(o) list(o$metadata, o$summary$quantiles, o$scores, o$metadata$schema_version)
    ))
  }
  stop("Unknown case_id: ", case_id)
}

## -------------------------------------------------------------------------
## Isolated subprocess worker mode (--worker) for peak RSS + cold timings
## -------------------------------------------------------------------------
args <- commandArgs(trailingOnly = TRUE)
if (length(args) >= 4L && identical(args[1L], "--worker")) {
  op <- args[2L]
  case_id <- args[3L]
  fpath <- args[4L]
  rdsi_path <- ""
  if (length(args) >= 5L && !identical(args[5L], "NONE")) rdsi_path <- args[5L]
  extra_path <- ""
  if (length(args) >= 6L && !identical(args[6L], "NONE")) extra_path <- args[6L]
  extra_start <- 1L
  if (length(args) >= 7L) extra_start <- as.integer(args[7L])
  extra_n <- 100L
  if (length(args) >= 8L) extra_n <- as.integer(args[8L])
  cs <- cases[[case_id]]

  t0 <- proc.time()[["elapsed"]]
  if (op == "workflow_base") {
    x <- readRDS(fpath)
    t1 <- proc.time()[["elapsed"]]
    res <- cs$base_obj(x)
    t2 <- proc.time()[["elapsed"]]
    cat(sprintf("STAGE1=%.6f TOTAL=%.6f\n", t1 - t0, t2 - t0))
  } else if (op == "workflow_cold") {
    idx <- indexRDS(fpath)
    t1 <- proc.time()[["elapsed"]]
    res <- cs$rdsi_extract(idx)
    t2 <- proc.time()[["elapsed"]]
    if (nzchar(rdsi_path) && !file.exists(rdsi_path)) {
      rdsi_save_index(idx, rdsi_path)
    }
    cat(sprintf("STAGE1=%.6f TOTAL=%.6f\n", t1 - t0, t2 - t0))
  } else if (op == "workflow_warm") {
    idx <- rdsi_load_index(file = fpath, index_file = rdsi_path)
    res <- cs$rdsi_extract(idx)
    t1 <- proc.time()[["elapsed"]]
    cat(sprintf("ELAPSED=%.6f\n", t1 - t0))
  } else if (op == "warm_subobj_back") {
    idx <- rdsi_load_index(file = fpath, index_file = rdsi_path)
    res <- rdsi_extract_objs(idx, extra_path)
    t1 <- proc.time()[["elapsed"]]
    cat(sprintf("ELAPSED=%.6f\n", t1 - t0))
  } else if (op == "warm_df_slice_mid") {
    idx <- rdsi_load_index(file = fpath, index_file = rdsi_path)
    res <- rdsi_extract_df_slice(idx, extra_path, extra_start, extra_n)
    t1 <- proc.time()[["elapsed"]]
    cat(sprintf("ELAPSED=%.6f\n", t1 - t0))
  } else if (op == "obj_sizes") {
    x <- readRDS(fpath)
    os <- as.numeric(utils::object.size(x))
    ls <- NA_real_
    if (requireNamespace("lobstr", quietly = TRUE)) {
      ls <- as.numeric(lobstr::obj_size(x))
    }
    cat(sprintf("OBJ_SIZE=%.0f LOBSTR_SIZE=%.0f\n", os, ls))
  } else {
    stop("Unknown worker op: ", op)
  }
  quit(save = "no", status = 0L)
}

## -------------------------------------------------------------------------
## Main orchestrator
## -------------------------------------------------------------------------
data_dir <- "bench_data"
out_dir <- "inst/bench/results"
n_reps <- 3L
scales_csv <- ""
formats_csv <- paste(ALL_FORMATS, collapse = ",")

if (length(args) >= 1L && nzchar(args[1L])) data_dir <- args[1L]
if (length(args) >= 2L && nzchar(args[2L])) out_dir <- args[2L]
if (length(args) >= 3L && nzchar(args[3L])) n_reps <- as.integer(args[3L])
if (length(args) >= 4L && nzchar(args[4L])) scales_csv <- args[4L]
if (length(args) >= 5L && nzchar(args[5L])) formats_csv <- args[5L]

formats <- strsplit(formats_csv, ",", fixed = TRUE)[[1L]]
stopifnot(all(formats %in% ALL_FORMATS))

if (nzchar(scales_csv)) {
  scale_strs <- vapply(
    as.numeric(strsplit(scales_csv, ",", fixed = TRUE)[[1L]]),
    function(s) sprintf("%.2f", s),
    character(1L)
  )
} else {
  found <- list.files(data_dir, pattern = "^01_wide_df_scale_[0-9]+\\.[0-9]+\\.rds$")
  scale_strs <- sort(unique(sub("^01_wide_df_scale_([0-9]+\\.[0-9]+)\\.rds$", "\\1", found)))
  if (length(scale_strs) == 0L) {
    stop("No *_scale_*.rds files found in ", data_dir)
  }
}

dir.create(out_dir, recursive = TRUE, showWarnings = FALSE)
meta_tsv <- file.path(out_dir, "run_meta.tsv")
fixtures_tsv <- file.path(out_dir, "fixtures.tsv")
timings_tsv <- file.path(out_dir, "timings.tsv")

run_timestamp <- format(Sys.time(), "%Y-%m-%dT%H:%M:%S%z")
git_sha <- tryCatch(
  trimws(system2("git", c("rev-parse", "--short", "HEAD"), stdout = TRUE, stderr = FALSE)[1L]),
  error = function(e) NA_character_
)
tsv_header_comment <- sprintf("# timestamp=%s\tcommit=%s", run_timestamp, git_sha)

append_tsv <- function(df, path) {
  exists_nonempty <- file.exists(path) && file.info(path)$size > 0
  if (!exists_nonempty) {
    writeLines(c(tsv_header_comment, paste(names(df), collapse = "\t")), con = path)
  }
  write.table(
    df, file = path, sep = "\t", quote = FALSE, row.names = FALSE,
    col.names = FALSE, append = TRUE
  )
}

meta_row <- data.frame(
  timestamp = run_timestamp,
  git_sha   = git_sha,
  r_version = paste(R.version$major, R.version$minor, sep = "."),
  os        = Sys.info()[["sysname"]],
  arch      = Sys.info()[["machine"]],
  n_reps    = n_reps,
  data_dir  = data_dir,
  stringsAsFactors = FALSE
)
append_tsv(meta_row, meta_tsv)

## Load already-completed keys for resumability
done_cells <- character(0)
done_index_only <- character(0)
done_inmem <- character(0)
if (file.exists(timings_tsv) && file.info(timings_tsv)$size > 0) {
  prev <- read.table(timings_tsv, header = TRUE, sep = "\t", comment.char = "#", stringsAsFactors = FALSE)
  done_cells <- unique(paste(prev$case, sprintf("%.2f", as.numeric(prev$scale)), prev$format, sep = "|"))
  prev_idx <- prev[prev$format == "index_only", , drop = FALSE]
  done_index_only <- unique(paste(prev_idx$case, sprintf("%.2f", as.numeric(prev_idx$scale)), sep = "|"))
  prev_im <- prev[prev$format == "in_memory", , drop = FALSE]
  done_inmem <- unique(paste(prev_im$case, sprintf("%.2f", as.numeric(prev_im$scale)), sep = "|"))
}

done_fixtures <- character(0)
if (file.exists(fixtures_tsv) && file.info(fixtures_tsv)$size > 0) {
  prev_f <- read.table(fixtures_tsv, header = TRUE, sep = "\t", comment.char = "#", stringsAsFactors = FALSE)
  done_fixtures <- unique(paste(prev_f$case, sprintf("%.2f", as.numeric(prev_f$scale)), prev_f$format, sep = "|"))
}

run_worker <- function(op, case_id, fpath, rdsi_path = "NONE", extra_path = "NONE", extra_start = 1L, extra_n = 100L) {
  if (!nzchar(rdsi_path)) rdsi_path <- "NONE"
  if (!nzchar(extra_path)) extra_path <- "NONE"
  res <- run_timed_rscript(
    this_script,
    c("--worker", op, case_id, fpath, rdsi_path, extra_path, as.character(extra_start), as.character(extra_n))
  )
  st_line <- grep("^STAGE1=", res$out, value = TRUE)
  if (length(st_line) >= 1L) {
    toks <- strsplit(st_line[1L], " ", fixed = TRUE)[[1L]]
    return(list(
      stage1_s  = as.numeric(sub("^STAGE1=", "", toks[1L])),
      elapsed_s = as.numeric(sub("^TOTAL=", "", toks[2L])),
      rss_mb    = res$rss_mb
    ))
  }
  el_line <- grep("^ELAPSED=", res$out, value = TRUE)
  if (length(el_line) < 1L) {
    stop("Worker failed (", op, ", ", case_id, ", ", basename(fpath), "):\n",
         paste(res$out, collapse = "\n"))
  }
  list(
    stage1_s  = NA_real_,
    elapsed_s = as.numeric(sub("^ELAPSED=", "", el_line[1L])),
    rss_mb    = res$rss_mb
  )
}

measure_obj_sizes <- function(case_id, raw_path) {
  res <- run_timed_rscript(this_script, c("--worker", "obj_sizes", case_id, raw_path, "NONE"))
  ln <- grep("^OBJ_SIZE=", res$out, value = TRUE)
  if (length(ln) < 1L) {
    stop("obj_sizes worker failed for ", raw_path, ":\n", paste(res$out, collapse = "\n"))
  }
  toks <- strsplit(ln[1L], " ", fixed = TRUE)[[1L]]
  list(
    obj_size    = as.numeric(sub("^OBJ_SIZE=", "", toks[1L])),
    lobstr_size = as.numeric(sub("^LOBSTR_SIZE=", "", toks[2L]))
  )
}

make_row <- function(case_id, scale_num, fmt, op, position = NA_character_,
                     slice_n = NA_integer_, slice_start = NA_integer_,
                     rep = 1L, elapsed_s = NA_real_, rss_mb = NA_real_,
                     target_bytes = NA_real_, n_matches = NA_integer_) {
  data.frame(
    case         = case_id,
    scale        = scale_num,
    format       = fmt,
    op           = op,
    position     = position,
    slice_n      = slice_n,
    slice_start  = slice_start,
    rep          = as.integer(rep),
    elapsed_s    = round(elapsed_s, 6),
    rss_mb       = round(rss_mb, 2),
    target_bytes = target_bytes,
    n_matches    = as.integer(n_matches),
    stringsAsFactors = FALSE
  )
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

total_cells <- length(scale_strs) * length(cases) * length(formats)
cell_i <- 0L
run_t0 <- proc.time()[["elapsed"]]

cat(sprintf("Profiling scales=[%s], formats=[%s], n_reps=%d (%d cells) -> %s\n",
            paste(scale_strs, collapse = ","), paste(formats, collapse = ","),
            n_reps, total_cells, out_dir))
flush.console()

for (scale_str in scale_strs) {
  scale_num <- as.numeric(scale_str)
  for (cid in names(cases)) {
    raw_path <- fixture_path(data_dir, cid, scale_str, "raw")
    if (!file.exists(raw_path)) {
      cell_i <- cell_i + length(formats)
      cat(sprintf("Skipping missing raw fixture: %s [total %s]\n",
                  basename(raw_path), format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
      next
    }
    uncomp_bytes <- as.numeric(file.info(raw_path)$size)
    raw_idx <- indexRDS(raw_path)
    n_elts <- length(rdsi_all_elt_paths(raw_idx))
    targets <- case_targets(cid, raw_idx)
    tbytes_cache <- new.env(hash = TRUE, parent = emptyenv())
    get_target_bytes <- function(key, val) {
      if (exists(key, envir = tbytes_cache, inherits = FALSE)) {
        return(get(key, envir = tbytes_cache, inherits = FALSE))
      }
      b <- serialized_nbytes(val)
      assign(key, b, envir = tbytes_cache)
      b
    }

    ## Compute object.size & lobstr::obj_size once per (case, scale) if any fixture row is needed
    need_any_fixture <- any(!paste(cid, scale_str, formats, sep = "|") %in% done_fixtures)
    sizes <- list(obj_size = NA_real_, lobstr_size = NA_real_)
    if (need_any_fixture) {
      sizes <- measure_obj_sizes(cid, raw_path)
    }

    ## Once per (case, scale): index-only ops (inspectRDS + RDSIPath) & recompress
    idx_key <- paste(cid, scale_str, sep = "|")
    if (!(idx_key %in% done_index_only)) {
      cat(sprintf("=== [index-only] %s scale=%s (n_elts=%d, raw=%.1f MB) [total %s] ===\n",
                  cid, scale_str, n_elts, uncomp_bytes / (1024^2),
                  format_dur(proc.time()[["elapsed"]] - run_t0)))
      flush.console()
      idx_rows <- list()

      for (r in seq_len(n_reps)) {
        t0 <- proc.time()[["elapsed"]]
        capture.output(inspectRDS(raw_idx, max_depth = 0L))
        idx_rows[[length(idx_rows) + 1L]] <- make_row(
          cid, scale_num, "index_only", "inspect_d0", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0
        )

        t0 <- proc.time()[["elapsed"]]
        capture.output(inspectRDS(raw_idx, max_depth = 3L))
        idx_rows[[length(idx_rows) + 1L]] <- make_row(
          cid, scale_num, "index_only", "inspect_d3", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0
        )

        t0 <- proc.time()[["elapsed"]]
        em <- rdsi_normalize_path(targets$easy_path, raw_idx)
        idx_rows[[length(idx_rows) + 1L]] <- make_row(
          cid, scale_num, "index_only", "rdsipath_easy", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0, n_matches = length(em)
        )

        t0 <- proc.time()[["elapsed"]]
        hm <- rdsi_normalize_path(targets$hard_path, raw_idx)
        idx_rows[[length(idx_rows) + 1L]] <- make_row(
          cid, scale_num, "index_only", "rdsipath_hard", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0, n_matches = length(hm)
        )
      }

      append_tsv(do.call(rbind, idx_rows), timings_tsv)
      done_index_only <- c(done_index_only, idx_key)
    }

    ## Once per (case, scale): in-memory base-R baseline ops
    if (!(idx_key %in% done_inmem)) {
      im_t0 <- proc.time()[["elapsed"]]
      cat(sprintf("=== [in-memory] %s scale=%s (raw=%.1f MB) [total %s] ===\n",
                  cid, scale_str, uncomp_bytes / (1024^2),
                  format_dur(im_t0 - run_t0)))
      flush.console()
      x <- readRDS(raw_path)
      tgts <- inmem_targets(cid, x)
      im_rows <- list()

      for (r in seq_len(n_reps)) {
        t0 <- proc.time()[["elapsed"]]
        res <- cases[[cid]]$base_obj(x)
        im_rows[[length(im_rows) + 1L]] <- make_row(
          cid, scale_num, "in_memory", "workflow_inmem", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0
        )

        t0 <- proc.time()[["elapsed"]]
        capture.output(utils::str(x, max.level = 0L))
        im_rows[[length(im_rows) + 1L]] <- make_row(
          cid, scale_num, "in_memory", "inspect_d0", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0
        )

        t0 <- proc.time()[["elapsed"]]
        capture.output(utils::str(x, max.level = 3L))
        im_rows[[length(im_rows) + 1L]] <- make_row(
          cid, scale_num, "in_memory", "inspect_d3", rep = r,
          elapsed_s = proc.time()[["elapsed"]] - t0
        )
      }

      for (pos in names(tgts$subobjs)) {
        fn <- tgts$subobjs[[pos]]
        t_bytes <- NA_real_
        tkey <- paste("subobj", pos, sep = "|")
        for (r in seq_len(n_reps)) {
          t0 <- proc.time()[["elapsed"]]
          val <- fn(x)
          dt <- proc.time()[["elapsed"]] - t0
          if (r == 1L) t_bytes <- get_target_bytes(tkey, val)
          im_rows[[length(im_rows) + 1L]] <- make_row(
            cid, scale_num, "in_memory", "extract_subobj", position = pos, rep = r,
            elapsed_s = dt, target_bytes = t_bytes
          )
        }
      }

      if (!is.null(tgts$multi_or)) {
        t_bytes <- NA_real_
        for (r in seq_len(n_reps)) {
          t0 <- proc.time()[["elapsed"]]
          val <- tgts$multi_or(x)
          dt <- proc.time()[["elapsed"]] - t0
          if (r == 1L) t_bytes <- get_target_bytes("multi_or", val)
          im_rows[[length(im_rows) + 1L]] <- make_row(
            cid, scale_num, "in_memory", "extract_multi_or", rep = r,
            elapsed_s = dt, target_bytes = t_bytes, n_matches = length(val)
          )
        }
      }

      im_slice_specs <- list(
        extract_vec_slice = tgts$vec_slice,
        extract_str_slice = tgts$str_slice
      )
      for (sop in names(im_slice_specs)) {
        sp <- im_slice_specs[[sop]]
        if (is.null(sp)) next
        for (w_req in c(100L, 10000L)) {
          pos_list <- slice_positions(sp$len, w_req)
          if (is.null(pos_list)) next
          for (pos in names(pos_list)) {
            ps <- pos_list[[pos]]
            t_bytes <- NA_real_
            tkey <- paste(sop, pos, ps$n, sep = "|")
            for (r in seq_len(n_reps)) {
              t0 <- proc.time()[["elapsed"]]
              v <- sp$get(x)
              val <- v[seq.int(ps$start, length.out = ps$n)]
              dt <- proc.time()[["elapsed"]] - t0
              if (r == 1L) t_bytes <- get_target_bytes(tkey, val)
              im_rows[[length(im_rows) + 1L]] <- make_row(
                cid, scale_num, "in_memory", sop, position = pos,
                slice_n = ps$n, slice_start = ps$start, rep = r,
                elapsed_s = dt, target_bytes = t_bytes
              )
            }
          }
        }
      }

      if (!is.null(tgts$df_slice)) {
        sp <- tgts$df_slice
        for (w_req in c(100L, 10000L)) {
          pos_list <- slice_positions(sp$len, w_req)
          if (is.null(pos_list)) next
          for (pos in names(pos_list)) {
            ps <- pos_list[[pos]]
            t_bytes <- NA_real_
            tkey <- paste("df_slice", pos, ps$n, sep = "|")
            for (r in seq_len(n_reps)) {
              t0 <- proc.time()[["elapsed"]]
              df_obj <- sp$get(x)
              val <- df_obj[seq.int(ps$start, length.out = ps$n), , drop = FALSE]
              dt <- proc.time()[["elapsed"]] - t0
              if (r == 1L) t_bytes <- get_target_bytes(tkey, val)
              im_rows[[length(im_rows) + 1L]] <- make_row(
                cid, scale_num, "in_memory", "extract_df_slice", position = pos,
                slice_n = ps$n, slice_start = ps$start, rep = r,
                elapsed_s = dt, target_bytes = t_bytes
              )
            }
          }
        }
      }

      append_tsv(do.call(rbind, im_rows), timings_tsv)
      done_inmem <- c(done_inmem, idx_key)
      rm(x)
      gc(FALSE)
    }

    ## Per-format profiling
    for (fmt in formats) {
      cell_i <- cell_i + 1L
      cell_key <- paste(cid, scale_str, fmt, sep = "|")
      fpath <- fixture_path(data_dir, cid, scale_str, fmt)
      if (!file.exists(fpath)) {
        cat(sprintf("[%d/%d] Skipping missing fixture: %s [total %s]\n",
                    cell_i, total_cells, basename(fpath),
                    format_dur(proc.time()[["elapsed"]] - run_t0)))
        flush.console()
        next
      }
      if (cell_key %in% done_cells && cell_key %in% done_fixtures) {
        cat(sprintf("[%d/%d] Skipping completed cell: %s [total %s]\n",
                    cell_i, total_cells, cell_key,
                    format_dur(proc.time()[["elapsed"]] - run_t0)))
        flush.console()
        next
      }

      cell_t0 <- proc.time()[["elapsed"]]
      cat(sprintf("[%d/%d] Profiling %s | scale=%s | format=%s (%.1f MB) [total %s] ...\n",
                  cell_i, total_cells, cid, scale_str, fmt,
                  file.info(fpath)$size / (1024^2),
                  format_dur(cell_t0 - run_t0)))
      flush.console()
      cell_rows <- list()

      idx_tmp <- tempfile(fileext = ".rdsi")
      file_bytes <- as.numeric(file.info(fpath)$size)

      ## Reuse raw_idx when fmt == "raw"; for compressed formats, workflow_cold
      ## rep 1 saves idx_tmp right after timing so we skip an extra indexRDS() pass.
      if (fmt == "raw") {
        rdsi_save_index(raw_idx, idx_tmp)
      }

      if (cell_key %in% done_cells) {
        if (!(cell_key %in% done_fixtures)) {
          if (!file.exists(idx_tmp)) rdsi_save_index(indexRDS(fpath), idx_tmp)
          f_row <- data.frame(
            case              = cid,
            scale             = scale_num,
            format            = fmt,
            file_path         = basename(fpath),
            file_bytes        = file_bytes,
            uncomp_bytes      = uncomp_bytes,
            rdsi_bytes        = as.numeric(file.info(idx_tmp)$size),
            n_elts            = n_elts,
            obj_size_bytes    = sizes$obj_size,
            lobstr_size_bytes = sizes$lobstr_size,
            stringsAsFactors  = FALSE
          )
          append_tsv(f_row, fixtures_tsv)
          done_fixtures <- c(done_fixtures, cell_key)
        }
        unlink(idx_tmp)
        next
      }

      ## Single-block xz: cap at 2 reps for scale <= 1.0 and 1 rep for scale > 1.0.
      cell_reps <- n_reps
      if (fmt == "xz") {
        cell_reps <- min(n_reps, 2L)
        if (scale_num > 1.0) cell_reps <- 1L
      }

      ## 1. Subprocess-isolated timings + peak RSS
      ## Run workflow_cold first so rep 1 writes idx_tmp for subsequent warm workers.
      for (r in seq_len(cell_reps)) {
        wc <- run_worker("workflow_cold", cid, fpath, idx_tmp)
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "indexRDS", rep = r,
          elapsed_s = wc$stage1_s
        )
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "workflow_cold", rep = r,
          elapsed_s = wc$elapsed_s, rss_mb = wc$rss_mb
        )

        wb <- run_worker("workflow_base", cid, fpath, idx_tmp)
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "readRDS", rep = r,
          elapsed_s = wb$stage1_s, rss_mb = wb$rss_mb
        )
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "workflow_base", rep = r,
          elapsed_s = wb$elapsed_s, rss_mb = wb$rss_mb
        )

        ww <- run_worker("workflow_warm", cid, fpath, idx_tmp)
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "workflow_warm", rep = r,
          elapsed_s = ww$elapsed_s, rss_mb = ww$rss_mb
        )

        w_back <- run_worker("warm_subobj_back", cid, fpath, idx_tmp,
                             extra_path = targets$subobjs[["back"]])
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "warm_subobj_back", position = "back", rep = r,
          elapsed_s = w_back$elapsed_s, rss_mb = w_back$rss_mb
        )
        if (!is.null(targets$df_slice)) {
          df_mid <- slice_positions(targets$df_slice$len, 100L)$mid
          w_df <- run_worker("warm_df_slice_mid", cid, fpath, idx_tmp,
                             extra_path = targets$df_slice$path,
                             extra_start = df_mid$start, extra_n = df_mid$n)
          cell_rows[[length(cell_rows) + 1L]] <- make_row(
            cid, scale_num, fmt, "warm_df_slice_mid", position = "mid",
            slice_n = df_mid$n, slice_start = df_mid$start, rep = r,
            elapsed_s = w_df$elapsed_s, rss_mb = w_df$rss_mb
          )
        }
      }

      rdsi_bytes <- as.numeric(file.info(idx_tmp)$size)
      if (!(cell_key %in% done_fixtures)) {
        f_row <- data.frame(
          case              = cid,
          scale             = scale_num,
          format            = fmt,
          file_path         = basename(fpath),
          file_bytes        = file_bytes,
          uncomp_bytes      = uncomp_bytes,
          rdsi_bytes        = rdsi_bytes,
          n_elts            = n_elts,
          obj_size_bytes    = sizes$obj_size,
          lobstr_size_bytes = sizes$lobstr_size,
          stringsAsFactors  = FALSE
        )
        append_tsv(f_row, fixtures_tsv)
        done_fixtures <- c(done_fixtures, cell_key)
      }

      idx_mem <- raw_idx
      if (fmt != "raw") {
        idx_mem <- rdsi_load_index(file = fpath, index_file = idx_tmp)
      }

      ## 2. Warm in-process timings: save, load, freshness
      for (r in seq_len(cell_reps)) {
        tmp_sv <- tempfile(fileext = ".rdsi")
        t0 <- proc.time()[["elapsed"]]
        rdsi_save_index(idx_mem, tmp_sv)
        dt <- proc.time()[["elapsed"]] - t0
        unlink(tmp_sv)
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "rdsi_save_index", rep = r,
          elapsed_s = dt, target_bytes = rdsi_bytes
        )

        t0 <- proc.time()[["elapsed"]]
        idx_ld <- rdsi_load_index(file = fpath, index_file = idx_tmp)
        dt <- proc.time()[["elapsed"]] - t0
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "rdsi_load_index", rep = r,
          elapsed_s = dt, target_bytes = rdsi_bytes
        )

        t0 <- proc.time()[["elapsed"]]
        ok_f <- rdsi_check_freshness(idx_ld, error = FALSE)
        dt <- proc.time()[["elapsed"]] - t0
        stopifnot(isTRUE(ok_f))
        cell_rows[[length(cell_rows) + 1L]] <- make_row(
          cid, scale_num, fmt, "rdsi_check_freshness", rep = r, elapsed_s = dt
        )
      }

      ## 3. Subobject extraction (front, mid, back)
      for (pos in names(targets$subobjs)) {
        p <- targets$subobjs[[pos]]
        t_bytes <- NA_real_
        tkey <- paste("subobj", pos, sep = "|")
        for (r in seq_len(cell_reps)) {
          t0 <- proc.time()[["elapsed"]]
          val <- rdsi_extract_objs(idx_mem, p)[[1L]]
          dt <- proc.time()[["elapsed"]] - t0
          if (r == 1L) t_bytes <- get_target_bytes(tkey, val)
          cell_rows[[length(cell_rows) + 1L]] <- make_row(
            cid, scale_num, fmt, "extract_subobj", position = pos, rep = r,
            elapsed_s = dt, target_bytes = t_bytes
          )
        }
      }

      ## 3b. Out-of-order multi-match | extraction
      if (!is.null(targets$multi_or)) {
        t_bytes <- NA_real_
        for (r in seq_len(cell_reps)) {
          t0 <- proc.time()[["elapsed"]]
          val <- rdsi_extract_objs(idx_mem, targets$multi_or)
          dt <- proc.time()[["elapsed"]] - t0
          if (r == 1L) t_bytes <- get_target_bytes("multi_or", val)
          cell_rows[[length(cell_rows) + 1L]] <- make_row(
            cid, scale_num, fmt, "extract_multi_or", rep = r,
            elapsed_s = dt, target_bytes = t_bytes, n_matches = length(val)
          )
        }
      }

      ## 4. Vector slicing (atomic & STRSXP, widths 100 and 10000, front/mid/back)
      slice_specs <- list(
        extract_vec_slice = targets$vec_slice,
        extract_str_slice = targets$str_slice
      )
      for (sop in names(slice_specs)) {
        sp <- slice_specs[[sop]]
        if (is.null(sp)) next
        for (w_req in c(100L, 10000L)) {
          pos_list <- slice_positions(sp$len, w_req)
          if (is.null(pos_list)) next
          for (pos in names(pos_list)) {
            ps <- pos_list[[pos]]
            t_bytes <- NA_real_
            tkey <- paste(sop, pos, ps$n, sep = "|")
            for (r in seq_len(cell_reps)) {
              t0 <- proc.time()[["elapsed"]]
              val <- rdsi_extract_slice(idx_mem, sp$path, ps$start, ps$n)[[1L]]
              dt <- proc.time()[["elapsed"]] - t0
              if (r == 1L) t_bytes <- get_target_bytes(tkey, val)
              cell_rows[[length(cell_rows) + 1L]] <- make_row(
                cid, scale_num, fmt, sop, position = pos,
                slice_n = ps$n, slice_start = ps$start, rep = r,
                elapsed_s = dt, target_bytes = t_bytes
              )
            }
          }
        }
      }

      ## 5. Data.frame slicing (widths 100 and 10000, front/mid/back)
      if (!is.null(targets$df_slice)) {
        sp <- targets$df_slice
        for (w_req in c(100L, 10000L)) {
          pos_list <- slice_positions(sp$len, w_req)
          if (is.null(pos_list)) next
          for (pos in names(pos_list)) {
            ps <- pos_list[[pos]]
            t_bytes <- NA_real_
            tkey <- paste("df_slice", pos, ps$n, sep = "|")
            for (r in seq_len(cell_reps)) {
              t0 <- proc.time()[["elapsed"]]
              val <- rdsi_extract_df_slice(idx_mem, sp$path, ps$start, ps$n)
              dt <- proc.time()[["elapsed"]] - t0
              if (r == 1L) t_bytes <- get_target_bytes(tkey, val)
              cell_rows[[length(cell_rows) + 1L]] <- make_row(
                cid, scale_num, fmt, "extract_df_slice", position = pos,
                slice_n = ps$n, slice_start = ps$start, rep = r,
                elapsed_s = dt, target_bytes = t_bytes
              )
            }
          }
        }
      }

      append_tsv(do.call(rbind, cell_rows), timings_tsv)
      done_cells <- c(done_cells, cell_key)
      unlink(idx_tmp)
      gc(FALSE)
      now <- proc.time()[["elapsed"]]
      cat(sprintf("[%d/%d] Done %s (cell %s | total %s)\n",
                  cell_i, total_cells, cell_key,
                  format_dur(now - cell_t0), format_dur(now - run_t0)))
      flush.console()
    }
  }
}

cat(sprintf("\nProfiling complete in %s. Results in:\n  %s\n  %s\n  %s\n",
            format_dur(proc.time()[["elapsed"]] - run_t0),
            meta_tsv, fixtures_tsv, timings_tsv))
flush.console()
