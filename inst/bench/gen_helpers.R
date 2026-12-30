# Shared argument parsing and writer helpers for inst/bench/gen_*.R scripts.
# Writes uncompressed (.rds), gzip (_gz.rds), bzip2 (_bz2.rds), BGZF (_bgzf.rds),
# single-block XZ (_xz.rds), and blocked XZ (_blockxz.rds) variants from a single
# in-memory R object.

parse_gen_args <- function(args = commandArgs(trailingOnly = TRUE)) {
  force <- "--force" %in% args
  pos <- args[args != "--force"]

  out_dir <- "bench_data"
  scale <- 1.0
  ncores <- min(5L, max(1L, parallel::detectCores() - 2L))
  if (length(pos) >= 1L) {
    out_dir <- pos[1L]
  }
  if (length(pos) >= 2L) {
    scale <- suppressWarnings(as.numeric(pos[2L]))
    if (!is.finite(scale) || scale <= 0) {
      stop("scale must be a single positive finite number (got: ", pos[2L], ")")
    }
  }
  if (length(pos) >= 3L) {
    ncores <- suppressWarnings(as.integer(pos[3L]))
    if (is.na(ncores) || ncores < 1L) {
      stop("ncores must be a positive integer (got: ", pos[3L], ")")
    }
    ncores <- min(6L, ncores)
  }
  if (length(pos) >= 4L) {
    force <- isTRUE(as.logical(pos[4L]))
  }
  list(out_dir = out_dir, scale = scale, ncores = ncores, force = force)
}

bench_variant_paths <- function(file) {
  stem_path <- sub("\\.rds$", "", file, ignore.case = TRUE)
  c(
    raw     = paste0(stem_path, ".rds"),
    gz      = paste0(stem_path, "_gz.rds"),
    bz2     = paste0(stem_path, "_bz2.rds"),
    bgzf    = paste0(stem_path, "_bgzf.rds"),
    xz      = paste0(stem_path, "_xz.rds"),
    blockxz = paste0(stem_path, "_blockxz.rds")
  )
}

stream_compress <- function(src, dst, conn_fn) {
  in_con <- file(src, open = "rb")
  out_con <- conn_fn(dst)
  tryCatch({
    repeat {
      buf <- readBin(in_con, what = "raw", n = 1048576L)
      if (length(buf) == 0L) break
      writeBin(buf, out_con)
    }
  }, finally = {
    close(out_con)
    close(in_con)
  })
}

write_xz_variants <- function(raw_path, force = FALSE) {
  paths <- bench_variant_paths(raw_path)
  raw_mb <- file.info(raw_path)$size / (1024^2)

  if (isTRUE(force) || !file.exists(paths[["xz"]])) {
    t0 <- proc.time()[["elapsed"]]
    stream_compress(raw_path, paths[["xz"]], function(p) xzfile(p, open = "wb", compression = 6L))
    dt <- proc.time()[["elapsed"]] - t0
    cat(sprintf(
      "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
      basename(paths[["xz"]]), raw_mb, file.info(paths[["xz"]])$size / (1024^2), dt
    ))
  } else {
    cat(sprintf("Skipping existing %s\n", basename(paths[["xz"]])))
  }

  if (isTRUE(force) || !file.exists(paths[["blockxz"]])) {
    t0 <- proc.time()[["elapsed"]]
    indexrds::rdsi_recompress(raw_path, paths[["blockxz"]], format = "blockxz")
    dt <- proc.time()[["elapsed"]] - t0
    cat(sprintf(
      "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
      basename(paths[["blockxz"]]), raw_mb, file.info(paths[["blockxz"]])$size / (1024^2), dt
    ))
  } else {
    cat(sprintf("Skipping existing %s\n", basename(paths[["blockxz"]])))
  }
}

write_bench_rds <- function(obj, file, force = FALSE) {
  paths <- bench_variant_paths(file)
  dir.create(dirname(paths[["raw"]]), recursive = TRUE, showWarnings = FALSE)

  if (isTRUE(force) || !file.exists(paths[["raw"]])) {
    t0 <- proc.time()[["elapsed"]]
    saveRDS(obj, paths[["raw"]], compress = FALSE)
    dt <- proc.time()[["elapsed"]] - t0
    cat(sprintf("Wrote %s (%.1f MB, %.2fs)\n",
                basename(paths[["raw"]]), file.info(paths[["raw"]])$size / (1024^2), dt))
  } else {
    cat(sprintf("Skipping existing %s\n", basename(paths[["raw"]])))
  }
  raw_mb <- file.info(paths[["raw"]])$size / (1024^2)

  if (isTRUE(force) || !file.exists(paths[["gz"]])) {
    t0 <- proc.time()[["elapsed"]]
    stream_compress(paths[["raw"]], paths[["gz"]], function(p) gzfile(p, open = "wb", compression = 6L))
    dt <- proc.time()[["elapsed"]] - t0
    cat(sprintf(
      "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
      basename(paths[["gz"]]), raw_mb, file.info(paths[["gz"]])$size / (1024^2), dt
    ))
  } else {
    cat(sprintf("Skipping existing %s\n", basename(paths[["gz"]])))
  }

  if (isTRUE(force) || !file.exists(paths[["bz2"]])) {
    t0 <- proc.time()[["elapsed"]]
    stream_compress(paths[["raw"]], paths[["bz2"]], function(p) bzfile(p, open = "wb", compression = 9L))
    dt <- proc.time()[["elapsed"]] - t0
    cat(sprintf(
      "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
      basename(paths[["bz2"]]), raw_mb, file.info(paths[["bz2"]])$size / (1024^2), dt
    ))
  } else {
    cat(sprintf("Skipping existing %s\n", basename(paths[["bz2"]])))
  }

  if (isTRUE(force) || !file.exists(paths[["bgzf"]])) {
    t0 <- proc.time()[["elapsed"]]
    indexrds::rdsi_recompress(paths[["raw"]], paths[["bgzf"]], format = "bgzf")
    dt <- proc.time()[["elapsed"]] - t0
    cat(sprintf(
      "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
      basename(paths[["bgzf"]]), raw_mb, file.info(paths[["bgzf"]])$size / (1024^2), dt
    ))
  } else {
    cat(sprintf("Skipping existing %s\n", basename(paths[["bgzf"]])))
  }

  write_xz_variants(paths[["raw"]], force = force)
}
