# Shared writer helper for inst/bench/gen_*.R scripts.
# Writes uncompressed (.rds), gzip (_gz.rds), bzip2 (_bz2.rds), and BGZF
# (_bgzf.rds) variants from a single in-memory R object.

bgzf_block <- function(chunk, tmp) {
  if (length(chunk) == 0L) {
    return(as.raw(c(
      0x1f, 0x8b, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff,
      0x06, 0x00, 0x42, 0x43, 0x02, 0x00, 0x1b, 0x00,
      0x03, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    )))
  }
  gcon <- gzfile(tmp, open = "wb", compression = 6L)
  writeBin(chunk, gcon)
  close(gcon)
  gz <- readBin(tmp, what = "raw", n = file.info(tmp)$size)
  bsize <- length(gz) + 8L - 1L
  stopifnot(bsize <= 65535L)
  hdr <- gz[1:10]
  hdr[4L] <- as.raw(0x04)
  hdr[10L] <- as.raw(0xff)
  fextra <- as.raw(c(
    0x06, 0x00,
    0x42, 0x43,
    0x02, 0x00,
    bitwAnd(bsize, 0xffL), bitwShiftR(bsize, 8L)
  ))
  c(hdr, fextra, gz[11:length(gz)])
}

compress_bgzf <- function(src, dst, step = 65280L) {
  in_con <- file(src, open = "rb")
  on.exit(close(in_con), add = TRUE)
  out_con <- file(dst, open = "wb")
  on.exit(close(out_con), add = TRUE)
  tmp <- tempfile(fileext = ".gz")
  on.exit(unlink(tmp), add = TRUE)
  repeat {
    buf <- readBin(in_con, what = "raw", n = step)
    if (length(buf) == 0L) break
    writeBin(bgzf_block(buf, tmp), out_con)
  }
  writeBin(bgzf_block(raw(0), tmp), out_con)
}

write_bench_rds <- function(obj, out_dir, stem) {
  dir.create(out_dir, recursive = TRUE, showWarnings = FALSE)
  raw_path <- file.path(out_dir, paste0(stem, ".rds"))
  gz_path <- file.path(out_dir, paste0(stem, "_gz.rds"))
  bz2_path <- file.path(out_dir, paste0(stem, "_bz2.rds"))
  bgzf_path <- file.path(out_dir, paste0(stem, "_bgzf.rds"))

  t0 <- proc.time()[["elapsed"]]
  saveRDS(obj, raw_path, compress = FALSE)
  dt <- proc.time()[["elapsed"]] - t0
  raw_mb <- file.info(raw_path)$size / (1024^2)
  cat(sprintf("Wrote %s (%.1f MB, %.2fs)\n", basename(raw_path), raw_mb, dt))

  t0 <- proc.time()[["elapsed"]]
  saveRDS(obj, gz_path, compress = "gzip")
  dt <- proc.time()[["elapsed"]] - t0
  cat(sprintf(
    "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
    basename(gz_path), raw_mb, file.info(gz_path)$size / (1024^2), dt
  ))

  t0 <- proc.time()[["elapsed"]]
  saveRDS(obj, bz2_path, compress = "bzip2")
  dt <- proc.time()[["elapsed"]] - t0
  cat(sprintf(
    "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
    basename(bz2_path), raw_mb, file.info(bz2_path)$size / (1024^2), dt
  ))

  t0 <- proc.time()[["elapsed"]]
  compress_bgzf(raw_path, bgzf_path)
  dt <- proc.time()[["elapsed"]] - t0
  cat(sprintf(
    "Wrote %s (%.1f MB -> %.1f MB, %.2fs)\n",
    basename(bgzf_path), raw_mb, file.info(bgzf_path)$size / (1024^2), dt
  ))
}
