source("helpers.R", local = TRUE)

big_obj <- list(
  head = "start",
  vals = seq_len(50000L) * 1.5, # ~400 KB -> spans multiple 64 KB blocks
  tail = list(flag = TRUE, label = "caf\u00e9")
)
big_slice <- list(path = "/vals", start = 25000L, n = 100L, exp = big_obj$vals[25000:25099])

## Streaming writers (saveRDS_bgzf, saveRDS_blockxz)
writer_specs <- list(
  bgzf_def    = list(fn = saveRDS_bgzf,    args = list(),                                   codec = "bgzf"),
  bgzf_v2     = list(fn = saveRDS_bgzf,    args = list(version = 2L),                       codec = "bgzf"),
  bgzf_c0     = list(fn = saveRDS_bgzf,    args = list(compression = 0L),                   codec = "bgzf"),
  bgzf_c9     = list(fn = saveRDS_bgzf,    args = list(compression = 9L),                   codec = "bgzf"),
  blockxz_def = list(fn = saveRDS_blockxz, args = list(block_size = 65536),                 codec = "blockxz"),
  blockxz_v2  = list(fn = saveRDS_blockxz, args = list(block_size = 65536, version = 2L),   codec = "blockxz"),
  blockxz_c0  = list(fn = saveRDS_blockxz, args = list(block_size = 65536, compression = 0L), codec = "blockxz"),
  blockxz_c9  = list(fn = saveRDS_blockxz, args = list(block_size = 65536, compression = 9L), codec = "blockxz")
)

writer_sizes <- vapply(names(writer_specs), function(nm) {
  s <- writer_specs[[nm]]
  with_temp_file(".rds", function(f) {
    do.call(s$fn, c(list(big_obj, f), s$args))
    run_file_battery(f, big_obj, codec = s$codec, slice = big_slice, label = nm)
    file.info(f)$size
  })
}, numeric(1))

expect_true(writer_sizes[["bgzf_c0"]] > writer_sizes[["bgzf_c9"]])
expect_true(writer_sizes[["blockxz_c0"]] > writer_sizes[["blockxz_c9"]])

with_temp_file(".rds", function(f_dummy) {
  expect_error(saveRDS_bgzf(1L, ""))
  expect_error(saveRDS_bgzf(1L, f_dummy, version = 1L))
  expect_error(saveRDS_bgzf(1L, f_dummy, compression = 10L))
  expect_error(saveRDS_bgzf(1L, f_dummy, compression = -1L))
  expect_error(saveRDS_bgzf(1L, "/nonexistent_dir_rdsi_bgzf/out.rds"))
  expect_error(saveRDS_blockxz(1L, ""))
  expect_error(saveRDS_blockxz(1L, f_dummy, block_size = 0))
  expect_error(saveRDS_blockxz(1L, f_dummy, version = 1L))
  expect_error(saveRDS_blockxz(1L, f_dummy, compression = 10L))
  expect_error(saveRDS_blockxz(1L, f_dummy, compression = -1L))
  expect_error(saveRDS_blockxz(1L, "/nonexistent_dir_rdsi_bxz/out.rds"))
})

## rdsi_recompress across all source codecs & RData
with_temp_file(".rds", function(f_xz1) {
  saveRDS(big_obj, f_xz1, compress = "xz")
  src_gz <- file.path(test_data_dir, "zran_multi_gz.rds")

  recomp_specs <- list(
    xz_auto  = list(src = f_xz1,                                     fmt = "auto",    codec = "blockxz", cmp = "identical", slice = big_slice, ext = ".rds"),
    gz_auto  = list(src = src_gz,                                    fmt = "auto",    codec = "bgzf",    cmp = "identical", slice = NULL,      ext = ".rds"),
    gz_bxz   = list(src = src_gz,                                    fmt = "blockxz", codec = "blockxz", cmp = "identical", slice = NULL,      ext = ".rds"),
    bgzf_bxz = list(src = file.path(test_data_dir, "test_bgzf.rds"), fmt = "blockxz", codec = "blockxz", cmp = "env",       slice = NULL,      ext = ".rds"),
    bz_bgzf  = list(src = file.path(test_data_dir, "test_bz2.rds"),  fmt = "bgzf",    codec = "bgzf",    cmp = "env",       slice = NULL,      ext = ".rds"),
    bz_bxz   = list(src = file.path(test_data_dir, "test_bz2.rds"),  fmt = "blockxz", codec = "blockxz", cmp = "env",       slice = NULL,      ext = ".rds"),
    raw_bgzf = list(src = file.path(test_data_dir, "test.rds"),      fmt = "bgzf",    codec = "bgzf",    cmp = "env",       slice = NULL,      ext = ".rds"),
    raw_bxz  = list(src = file.path(test_data_dir, "test.rds"),      fmt = "blockxz", codec = "blockxz", cmp = "env",       slice = NULL,      ext = ".rds"),
    rd_bgzf  = list(src = file.path(test_data_dir, "test.RData"),    fmt = "bgzf",    codec = "bgzf",    cmp = "identical", slice = NULL,      ext = ".RData"),
    rd_bxz   = list(src = file.path(test_data_dir, "test.RData"),    fmt = "blockxz", codec = "blockxz", cmp = "identical", slice = NULL,      ext = ".RData")
  )

  invisible(lapply(names(recomp_specs), function(nm) {
    s <- recomp_specs[[nm]]
    with_temp_file(s$ext, function(out) {
      ret <- rdsi_recompress(s$src, out, format = s$fmt, block_size = 65536)
      expect_identical(ret, out, info = paste(nm, "ret_path"))
      run_file_battery(out, load_orig(s$src), codec = s$codec, cmp = s$cmp,
                       ref_idx = indexRDS(s$src), slice = s$slice, label = nm)
    })
  }))

  with_temp_file(".rds", function(f_trunc_gz) {
    writeBin(readBin(src_gz, "raw", n = 20L), f_trunc_gz)
    with_temp_file(".rds", function(f_err_out) {
      expect_error(rdsi_recompress("/nonexistent_rdsi_in.rds", f_err_out))
      expect_error(rdsi_recompress(f_xz1, f_xz1))
      expect_error(rdsi_recompress(f_trunc_gz, f_err_out))
      expect_error(rdsi_recompress(src_gz, f_err_out, format = "lz4"))
      expect_error(rdsi_recompress(src_gz, f_err_out, format = "blockxz", block_size = 0))
      expect_error(rdsi_recompress(src_gz, f_err_out, compression = 10L))
      expect_error(rdsi_recompress(src_gz, "/nonexistent_dir_rdsi_recomp/out.rds"))
    })
  })
})

## Multi-member bz2 (level 1 + level 9), padded multi-stream xz & non-BGZF FEXTRA gz
mc_obj <- list(head = seq_len(2000L), tail = "end_marker")
compress_chunk <- function(bytes, conn_fn) {
  with_temp_file(".tmp", function(f) {
    con <- conn_fn(f); writeBin(bytes, con); close(con)
    readBin(f, "raw", file.info(f)$size)
  })
}
raw_bytes <- with_temp_file(".rds", function(f) {
  saveRDS(mc_obj, f, compress = FALSE)
  readBin(f, "raw", file.info(f)$size)
})
mid <- length(raw_bytes) %/% 2L
p1 <- raw_bytes[seq_len(mid)]
p2 <- raw_bytes[seq.int(mid + 1L, length(raw_bytes))]

comp_cases <- list(
  multi_bz2 = list(
    recomp = TRUE,
    build = function() c(compress_chunk(p1, function(f) bzfile(f, "wb", compression = 1L)),
                         compress_chunk(p2, function(f) bzfile(f, "wb", compression = 9L)))
  ),
  padded_xz = list(
    recomp = FALSE,
    build = function() c(compress_chunk(p1, function(f) xzfile(f, "wb")),
                         as.raw(c(0L, 0L, 0L, 0L)),
                         compress_chunk(p2, function(f) xzfile(f, "wb")))
  ),
  fextra_gz = list(
    recomp = FALSE,
    build = function() {
      gz <- compress_chunk(raw_bytes, function(f) gzfile(f, "wb"))
      gz[4L] <- as.raw(bitwOr(as.integer(gz[4L]), 4L))
      c(gz[1L:10L], as.raw(c(0x06, 0x00, charToRaw("XY"), 0x02, 0x00, 0x00, 0x00)), gz[11L:length(gz)])
    }
  )
)

invisible(lapply(names(comp_cases), function(nm) {
  cs <- comp_cases[[nm]]
  with_temp_file(".rds", function(f) {
    writeBin(cs$build(), f)
    expect_identical(rdsi_extract_objs(indexRDS(f), "/tail")[[1L]], "end_marker", info = nm)
    if (isTRUE(cs$recomp)) {
      with_temp_file(".rds", function(f_out) {
        rdsi_recompress(f, f_out, format = "bgzf")
        expect_identical(readRDS(f_out), mc_obj, info = paste(nm, "recompress"))
      })
    }
  })
}))
