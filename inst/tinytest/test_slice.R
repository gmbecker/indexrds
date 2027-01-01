source("helpers.R", local = TRUE)

## Multi-element CPLXSXP, RAWSXP, STRSXP & VECSXP slicing across all 5 codecs
shared_env <- new.env(hash = FALSE, parent = baseenv())
shared_env$k <- 42L
fn_a <- function(x) x + 1L
fn_b <- function(x) x + 2L
environment(fn_a) <- shared_env
environment(fn_b) <- shared_env

slice_obj <- list(
  cplx = c(1 + 2i, -3.5 + 0.25i, NA_complex_, 0 - 7.125i, 42 + 99.5i, -0.5 - 0.5i),
  raw  = as.raw(0:255),
  chr  = c("alpha", "", NA_character_, "caf\u00e9", "omega", "tail_str"),
  lst  = list(1:3, list(a = "x", b = 2.5), shared_env, fn_a, fn_b, NULL),
  nil  = NULL
)
slice_modes <- c(raw = "none", gz = "gzip", bgzf = "bgzf", bz2 = "bzip2", xz = "xz")

invisible(lapply(names(slice_modes), function(m) {
  with_temp_file(".rds", function(tf) {
    comp <- slice_modes[[m]]
    if (comp == "none") {
      saveRDS(slice_obj, tf, compress = FALSE)
    } else if (comp == "bgzf") {
      saveRDS_bgzf(slice_obj, tf)
    } else {
      saveRDS(slice_obj, tf, compress = comp)
    }
    idx <- indexRDS(tf)
    lst_ref <- rdsi_extract_slice(idx, "/lst", 3, 3)[[1L]]
    mixed <- rdsi_extract_slice(idx, "/(cplx|raw|chr|lst)", 2, 2)

    expect_identical(rdsi_extract_slice(idx, "/cplx", 2, 4)[[1L]], slice_obj$cplx[2:5], info = m)
    expect_identical(rdsi_extract_slice(idx, "/cplx", 5, 2)[[1L]], slice_obj$cplx[5:6], info = m)
    expect_error(rdsi_extract_slice(idx, "/cplx", 5, 3), info = m)
    expect_identical(rdsi_extract_slice(idx, "/raw", 1, 16)[[1L]], slice_obj$raw[1:16], info = m)
    expect_identical(rdsi_extract_slice(idx, "/raw", 100, 50)[[1L]], slice_obj$raw[100:149], info = m)
    expect_identical(rdsi_extract_slice(idx, "/raw", 250, 7)[[1L]], slice_obj$raw[250:256], info = m)
    expect_error(rdsi_extract_slice(idx, "/raw", 250, 8), info = m)
    expect_identical(rdsi_extract_slice(idx, "/chr", 1, 3)[[1L]], slice_obj$chr[1:3], info = m)
    expect_identical(rdsi_extract_slice(idx, "/chr", 2, 4)[[1L]], slice_obj$chr[2:5], info = m)
    expect_identical(rdsi_extract_slice(idx, "/chr", 5, 2)[[1L]], slice_obj$chr[5:6], info = m)
    expect_identical(Encoding(rdsi_extract_slice(idx, "/chr", 4, 1)[[1L]]), "UTF-8", info = m)
    expect_error(rdsi_extract_slice(idx, "/chr", 5, 3), info = m)
    expect_identical(rdsi_extract_slice(idx, "/lst", 1, 2)[[1L]], unname(slice_obj$lst[1:2]), info = m)
    expect_equal(length(lst_ref), 3L, info = m)
    expect_identical(environment(lst_ref[[2L]]), lst_ref[[1L]], info = m)
    expect_identical(environment(lst_ref[[3L]]), lst_ref[[1L]], info = m)
    expect_identical(lst_ref[[1L]]$k, 42L, info = m)
    expect_identical(rdsi_extract_slice(idx, "/lst", 6, 1)[[1L]], list(NULL), info = m)
    expect_error(rdsi_extract_slice(idx, "/lst", 6, 2), info = m)
    expect_equal(length(mixed), 4L, info = m)
    expect_identical(mixed[[1L]], slice_obj$cplx[2:3], info = m)
    expect_identical(mixed[[2L]], slice_obj$raw[2:3], info = m)
    expect_identical(mixed[[3L]], slice_obj$chr[2:3], info = m)
    expect_identical(mixed[[4L]][[1L]], slice_obj$lst[[2L]], info = m)
    expect_error(rdsi_extract_slice(idx, "/nil", 1, 1), info = m)
  })
}))

## Expanded rdsi_extract_slice (keep_attrs, factor, POSIXlt, ALTREP) & rdsi_extract_df_slice
named_num <- structure(
  c(10.5, 20.5, 30.5, 40.5, 50.5, 60.5),
  names = paste0("n", 1:6), label = "weights", custom = "drop_in_auto"
)
fac <- structure(
  factor(c("lo", "hi", "mid", "lo", "hi", "mid"), levels = c("lo", "mid", "hi")),
  names = paste0("f", 1:6), extra = 123L
)
ord_fac <- structure(
  ordered(c("s", "m", "l", "m", "s", "l"), levels = c("s", "m", "l")),
  label = "size_ord", extra = "drop_me"
)
dt <- as.Date("2025-01-01") + 0:5
pt <- structure(
  as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:5) * 3600,
  custom = "pt_meta"
)
plt_utc <- structure(
  as.POSIXlt(as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:5) * 3661, tz = "UTC"),
  custom = "plt_meta"
)
plt_ny <- as.POSIXlt(
  c("2025-01-01 00:00:00", "2025-04-02 01:02:03", "2025-07-03 04:05:06",
    "2025-10-04 07:08:09", "2025-11-15 10:11:12", "2025-12-20 13:14:15"),
  tz = "America/New_York"
)
plt_named <- as.POSIXlt(
  as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:5) * 60, tz = "UTC"
)
names(plt_named) <- paste0("t", 1:6)
named_chr <- structure(
  c("a", "b", NA_character_, "caf\u00e9", "e", "f"),
  names = paste0("s", 1:6), label = "strings",
  "bob's_tag" = "quoted_attr", "has space" = "spaced_attr", "a/b" = "slash_attr"
)
named_lst <- structure(
  list(x1 = 1L, x2 = "two", x3 = 3.5, x4 = NULL, x5 = TRUE),
  class = "my_list", custom = "lst_meta"
)
alt_str_named <- setNames(as.character(1:20), paste0("k", 1:20))
attr(alt_str_named, "label") <- "seq_lbl"
attr(alt_str_named, "custom") <- 99L

base_df <- data.frame(
  idx_col = 1:10,
  def_str = as.character(1:10),
  num_col = seq(1.5, 15.0, by = 1.5),
  lgl_col = rep(c(TRUE, FALSE), 5L),
  chr_col = c("a", "b", NA_character_, "caf\u00e9", letters[5:10]),
  fac_col = factor(rep(c("lo", "hi"), 5L)),
  ord_col = ordered(rep(c("s", "m"), 5L), levels = c("s", "m")),
  dt_col  = as.Date("2025-06-01") + 0:9,
  stringsAsFactors = FALSE
)
base_df$plt_col <- as.POSIXlt(
  as.POSIXct("2025-01-01 00:00:00", tz = "UTC") + (0:9) * 3661, tz = "UTC"
)
base_df$lst_col <- lapply(1:10, function(i) seq_len(i %% 3L + 1L))

df_chr <- base_df; rownames(df_chr) <- paste0("row_", 1:10)
df_int <- base_df; attr(df_int, "row.names") <- seq(10L, 100L, by = 10L)
df_alt <- base_df; attr(df_alt, "row.names") <- 1:10
df_two <- data.frame(a = c(1L, 2L), b = c("x", "y"), stringsAsFactors = FALSE)
attr(df_two, "row.names") <- c(10L, 20L)

df_attrs <- base_df
attr(df_attrs, "label") <- "df_lbl"
attr(df_attrs, "df_meta") <- "always_kept"
attr(df_attrs$num_col, "label") <- "col_lbl"
attr(df_attrs$num_col, "col_meta") <- 42L

obj <- list(
  named_num = named_num, fac = fac, ord_fac = ord_fac, dt = dt, pt = pt,
  plt_utc = plt_utc, plt_ny = plt_ny, plt_named = plt_named,
  named_chr = named_chr, named_lst = named_lst,
  alt_int = 1:2000, alt_desc = 2000:1, alt_real = as.numeric(1:2000),
  alt_big_real = seq.int(1, 2^31 + 10),
  alt_str_int = as.character(1:1000),
  alt_str_dbl = as.character(seq(1.5, 20.5, by = 1)),
  alt_wrap_int = sort(c(5L, 2L, 8L, 1L, 4L, 3L)),
  alt_wrap_real = sort(c(5.5, 2.5, 8.5, 1.5, 4.5, 3.5)),
  alt_str_named = alt_str_named,
  df_auto = base_df, df_chr = df_chr, df_int = df_int, df_alt = df_alt,
  df_two = df_two, df_attrs = df_attrs
)

with_temp_file(".rds", function(f_main) {
  f_rdsi <- paste0(f_main, ".rdsi")
  on.exit(unlink(f_rdsi), add = TRUE)
  saveRDS(obj, f_main, compress = FALSE)
  idx <- indexRDS(f_main)
  rdsi_save_index(idx, f_rdsi)

  ## keep_attrs battery (auto, all, none)
  ka_cases <- list(
    num = list(
      path = "/named_num", start = 2L, n = 3L,
      auto = structure(named_num[2:4], label = "weights"),
      all  = structure(named_num[2:4], label = "weights", custom = "drop_in_auto"),
      none = unname(as.numeric(named_num[2:4]))
    ),
    fac = list(
      path = "/fac", start = 2L, n = 4L,
      auto = structure(fac[2:5], extra = NULL),
      all  = structure(fac[2:5], extra = 123L),
      none = as.integer(fac[2:5])
    ),
    ord_fac = list(
      path = "/ord_fac", start = 2L, n = 4L,
      auto = structure(ord_fac[2:5], label = "size_ord"),
      all  = structure(ord_fac[2:5], label = "size_ord", extra = "drop_me"),
      none = as.integer(ord_fac[2:5])
    ),
    dt = list(
      path = "/dt", start = 3L, n = 3L,
      auto = dt[3:5], all = dt[3:5], none = as.numeric(dt[3:5])
    ),
    pt = list(
      path = "/pt", start = 2L, n = 3L,
      auto = structure(pt[2:4], custom = NULL),
      all  = structure(pt[2:4], custom = "pt_meta"),
      none = as.numeric(pt[2:4])
    ),
    plt_utc = list(
      path = "/plt_utc", start = 2L, n = 3L,
      auto = structure(plt_utc[2:4], custom = NULL),
      all  = structure(plt_utc[2:4], custom = "plt_meta"),
      none = strip_attrs(plt_utc[2:4])
    ),
    plt_ny = list(
      path = "/plt_ny", start = 2L, n = 4L,
      auto = plt_ny[2:5], all = plt_ny[2:5], none = strip_attrs(plt_ny[2:5])
    ),
    plt_named = list(
      path = "/plt_named", start = 2L, n = 3L,
      auto = plt_named[2:4], all = plt_named[2:4],
      none = lapply(strip_attrs(plt_named[2:4]), unname)
    ),
    chr = list(
      path = "/named_chr", start = 3L, n = 3L,
      auto = structure(named_chr[3:5], label = "strings"),
      all  = structure(named_chr[3:5], label = "strings",
                       "bob's_tag" = "quoted_attr", "has space" = "spaced_attr",
                       "a/b" = "slash_attr"),
      none = unname(as.character(named_chr[3:5]))
    ),
    lst = list(
      path = "/named_lst", start = 2L, n = 3L,
      auto = structure(unclass(named_lst)[2:4], class = "my_list"),
      all  = structure(unclass(named_lst)[2:4], class = "my_list", custom = "lst_meta"),
      none = unname(unclass(named_lst)[2:4])
    ),
    alt_str_named = list(
      path = "/alt_str_named", start = 5L, n = 4L,
      auto = structure(setNames(as.character(5:8), paste0("k", 5:8)), label = "seq_lbl"),
      all  = structure(setNames(as.character(5:8), paste0("k", 5:8)), label = "seq_lbl", custom = 99L),
      none = as.character(5:8)
    )
  )
  invisible(lapply(names(ka_cases), function(nm) {
    cs <- ka_cases[[nm]]
    for (m in c("auto", "all", "none")) {
      expect_identical(rdsi_extract_slice(idx, cs$path, cs$start, cs$n, keep_attrs = m)[[1L]],
                       cs[[m]], info = paste(nm, m))
    }
  }))

  ## All built-in serializable ALTREP classes
  altrep_cases <- list(
    compact_int_sm  = list(path = "/alt_int",       start = 5,    n = 6,    exp = 5:10),
    compact_int_big = list(path = "/alt_int",       start = 100,  n = 1200, exp = 100:1299),
    compact_desc    = list(path = "/alt_desc",      start = 10,   n = 600,  exp = (2000:1)[10:609]),
    compact_real    = list(path = "/alt_real",      start = 100,  n = 1200, exp = as.numeric(100:1299)),
    compact_bigreal = list(path = "/alt_big_real",  start = 2^31, n = 5,    exp = as.numeric(2^31 + 0:4)),
    def_str_int     = list(path = "/alt_str_int",   start = 500,  n = 10,   exp = as.character(500:509)),
    def_str_dbl     = list(path = "/alt_str_dbl",   start = 3,    n = 5,    exp = as.character(seq(3.5, 7.5, by = 1))),
    wrap_int        = list(path = "/alt_wrap_int",  start = 2,    n = 4,    exp = c(2L, 3L, 4L, 5L)),
    wrap_real       = list(path = "/alt_wrap_real", start = 2,    n = 4,    exp = c(2.5, 3.5, 4.5, 5.5)),
    attr_altrep     = list(path = "/alt_str_named", start = 5,    n = 4,    exp = ka_cases$alt_str_named$auto)
  )
  invisible(lapply(names(altrep_cases), function(nm) {
    cs <- altrep_cases[[nm]]
    expect_true(rdsi_path_exists(paste0(cs$path, "[@@type = 'ALTREP_SXP']"), idx), info = paste(nm, "is_altrep"))
    expect_identical(rdsi_extract_slice(idx, cs$path, cs$start, cs$n)[[1L]], cs$exp, info = paste(nm, "slice"))
  }))

  ## Multi-match (mixed POSIXlt + non-POSIXlt), root POSIXlt, zero-match, file/rdsi dispatch & errors
  expect_identical(
    rdsi_extract_slice(idx, "/(named_num|fac|plt_ny)", 2L, 3L, keep_attrs = "auto"),
    list(ka_cases$num$auto, structure(fac[2:4], extra = NULL), plt_ny[2:4])
  )
  expect_identical(
    rdsi_extract_slice(idx, "/(named_num|fac|plt_ny)", 2L, 3L, keep_attrs = "none"),
    list(ka_cases$num$none, as.integer(fac[2:4]), strip_attrs(plt_ny[2:4]))
  )
  with_temp_file(".rds", function(f) {
    saveRDS(plt_ny, f, compress = FALSE)
    expect_identical(rdsi_extract_slice(f, "/", 2L, 3L)[[1L]], plt_ny[2:4])
  })
  expect_identical(rdsi_extract_slice(idx, "/no_such_elt", 1L, 2L, keep_attrs = "auto"), list())
  expect_identical(rdsi_extract_slice(idx, "/no_such_elt", 1L, 2L, keep_attrs = "none"), list())
  expect_identical(rdsi_extract_slice(f_main, "/named_num", 2L, 3L)[[1L]], ka_cases$num$auto)
  expect_identical(rdsi_extract_slice(f_rdsi, "/named_num", 2L, 3L)[[1L]], ka_cases$num$auto)
  expect_error(rdsi_extract_slice(idx, "/alt_int", 1995L, 10L))
  expect_error(rdsi_extract_slice(idx, "/alt_int", 2001L, 1L))
  expect_error(rdsi_extract_slice(idx, "/named_num", 1L, 2L, keep_attrs = "invalid"))

  ## rdsi_extract_df_slice across all 5 row.names modes & root/compressed files
  df_cases <- list(
    auto_head = list(path = "/df_auto", orig = base_df, start = 1L, n = 4L),
    auto_mid  = list(path = "/df_auto", orig = base_df, start = 4L, n = 5L),
    auto_one  = list(path = "/df_auto", orig = base_df, start = 7L, n = 1L),
    chr_head  = list(path = "/df_chr",  orig = df_chr,  start = 1L, n = 3L),
    chr_mid   = list(path = "/df_chr",  orig = df_chr,  start = 5L, n = 4L),
    int_head  = list(path = "/df_int",  orig = df_int,  start = 1L, n = 3L),
    int_mid   = list(path = "/df_int",  orig = df_int,  start = 6L, n = 4L),
    alt_head  = list(path = "/df_alt",  orig = df_alt,  start = 1L, n = 4L),
    alt_mid   = list(path = "/df_alt",  orig = df_alt,  start = 3L, n = 5L),
    two_head  = list(path = "/df_two",  orig = df_two,  start = 1L, n = 1L),
    two_tail  = list(path = "/df_two",  orig = df_two,  start = 2L, n = 1L)
  )
  invisible(lapply(names(df_cases), function(nm) {
    cs <- df_cases[[nm]]
    expect_identical(
      rdsi_extract_df_slice(idx, cs$path, cs$start, cs$n),
      cs$orig[seq.int(cs$start, length.out = cs$n), , drop = FALSE],
      info = nm
    )
  }))
  with_temp_file(".rds", function(f) {
    saveRDS(base_df, f, compress = FALSE)
    expect_identical(rdsi_extract_df_slice(f, "/", 3L, 4L), base_df[3:6, ])
  })
  with_temp_file(".rds", function(f) {
    saveRDS_bgzf(base_df, f)
    expect_identical(rdsi_extract_df_slice(f, "/", 5L, 4L), base_df[5:8, ])
  })

  ## data.frame-level attrs always kept; keep_attrs controls column attrs
  exp_df_auto <- df_attrs[3:6, ]; attr(exp_df_auto$num_col, "label") <- "col_lbl"
  exp_df_all  <- exp_df_auto;     attr(exp_df_all$num_col, "col_meta") <- 42L
  exp_none_l  <- unclass(df_attrs[3:6, ])
  exp_none_l$fac_col <- as.integer(exp_none_l$fac_col)
  exp_none_l$ord_col <- as.integer(exp_none_l$ord_col)
  exp_none_l$dt_col  <- as.numeric(exp_none_l$dt_col)
  exp_none_l$plt_col <- strip_attrs(exp_none_l$plt_col)
  exp_df_none <- structure(exp_none_l, class = "data.frame",
                           row.names = attr(df_attrs[3:6, ], "row.names"),
                           label = "df_lbl", df_meta = "always_kept")
  df_ka_exps <- list(auto = exp_df_auto, all = exp_df_all, none = exp_df_none)
  for (m in names(df_ka_exps)) {
    expect_identical(rdsi_extract_df_slice(idx, "/df_attrs", 3L, 4L, keep_attrs = m),
                     df_ka_exps[[m]], info = paste("df_attrs", m))
  }

  expect_error(rdsi_extract_df_slice(idx, "/df_auto", 8L, 5L))
  expect_error(rdsi_extract_df_slice(idx, "/df_chr", 8L, 5L))
  expect_error(rdsi_extract_df_slice(idx, "/df_alt", 8L, 5L))
  expect_error(rdsi_extract_df_slice(idx, "/df_auto", 0L, 2L))
  expect_error(rdsi_extract_df_slice(idx, "/df_auto", 1L, 0L))
  expect_error(rdsi_extract_df_slice(idx, "/df_auto", 1L, 2L, keep_attrs = "bogus"))
})

## Comprehensive STRSXP seek-registry & checkpoint battery (short, empty, exact-stride,
## multi-checkpoint, "", NA_character_, UTF-8, >32KB strings, vector @names, skipped ENVSXP,
## and .rdsi save/load round-trip across codecs).
local({
  env_with_str <- new.env(parent = emptyenv())
  env_with_str$hidden_big <- sprintf("env_%05d", seq_len(12000L))

  s_mixed <- c("", NA_character_, "ascii", "caf\u00e9", "\U0001f600", "")
  s_9999  <- sprintf("n9999_%05d", seq_len(9999L))
  s_10000 <- sprintf("n10k_%05d", seq_len(10000L))
  s_10001 <- sprintf("n10k1_%05d", seq_len(10001L))
  s_all_empty <- rep("", 12000L)
  s_all_na    <- rep(NA_character_, 12000L)
  s_big <- sprintf("elt_%05d", seq_len(25005L))
  ## >32KB string right before 10000 exercises consume_strsxp() rem_skip across a checkpoint
  s_big[9999L] <- paste(rep("LONGSTR_", 5000L), collapse = "")
  s_big[c(10000L, 10001L, 20000L, 20001L, 25005L)] <-
    c("", NA_character_, "caf\u00e9_20k", "after_20k", "very_last")
  ## Short-element-count, large-byte-size STRSXP (~700 KB) to exercise STRSXP_CHKPT_BYTES
  s_long_bytes <- sprintf("L%03d_%s", seq_len(350L), paste(rep("abcdefghij", 200L), collapse = ""))
  s_long_bytes[c(1L, 150L, 350L)] <- c("", NA_character_, "last_long")

  long_named <- seq_len(12005L)
  names(long_named) <- sprintf("nm_%05d", seq_len(12005L))
  short_named <- setNames(as.list(seq_len(10L)), paste0("sn_", seq_len(10L)))

  obj <- list(
    empty       = character(0),
    one_str     = "only",
    one_empty   = "",
    one_na      = NA_character_,
    mixed       = s_mixed,
    s_9999      = s_9999,
    s_10000     = s_10000,
    env_skip    = env_with_str,
    s_10001     = s_10001,
    all_empty   = s_all_empty,
    all_na      = s_all_na,
    big         = s_big,
    long_bytes  = s_long_bytes,
    long_named  = long_named,
    short_named = short_named,
    tail        = c("t1", "t2")
  )

  slice_checks <- list(
    list(path = "/one_str",           orig = "only",                  starts = 1L,                                  n = 1L),
    list(path = "/one_empty",         orig = "",                      starts = 1L,                                  n = 1L),
    list(path = "/one_na",            orig = NA_character_,           starts = 1L,                                  n = 1L),
    list(path = "/mixed",             orig = s_mixed,                 starts = c(1L, 2L, 4L, 6L),                   n = 1L),
    list(path = "/mixed",             orig = s_mixed,                 starts = c(1L, 2L),                           n = 5L),
    list(path = "/s_9999",            orig = s_9999,                  starts = c(1L, 5000L, 9995L),                 n = 5L),
    list(path = "/s_10000",           orig = s_10000,                 starts = c(1L, 9996L, 10000L),                n = 1L),
    list(path = "/s_10001",           orig = s_10001,                 starts = c(1L, 9999L, 10000L, 10001L),        n = 1L),
    list(path = "/all_empty",         orig = s_all_empty,             starts = c(1L, 9999L, 10001L, 11996L),        n = 5L),
    list(path = "/all_na",            orig = s_all_na,                starts = c(1L, 9999L, 10001L, 11996L),        n = 5L),
    list(path = "/big",               orig = s_big,                   starts = c(1L, 9998L, 10000L, 10001L, 15000L, 20000L, 20001L, 24996L), n = 10L),
    list(path = "/big",               orig = s_big,                   starts = 25005L,                              n = 1L),
    list(path = "/big",               orig = s_big,                   starts = c(500L, 10001L),                     n = 15000L),
    list(path = "/big",               orig = s_big,                   starts = 5000L,                               n = 20006L),
    list(path = "/long_bytes",        orig = s_long_bytes,            starts = c(1L, 125L, 150L, 260L, 346L),       n = 5L),
    list(path = "/long_bytes",        orig = s_long_bytes,            starts = c(10L, 140L),                        n = 200L),
    list(path = "/long_bytes",        orig = s_long_bytes,            starts = 1L,                                  n = 350L),
    list(path = "/long_named/@names", orig = names(long_named),       starts = c(1L, 9998L, 10001L, 12001L),        n = 5L),
    list(path = "/short_named/@names",orig = names(short_named),      starts = c(1L, 5L, 10L),                      n = 1L),
    list(path = "/tail",              orig = c("t1", "t2"),           starts = c(1L, 2L),                           n = 1L)
  )

  writers <- list(
    raw     = function(x, f) saveRDS(x, f, compress = FALSE),
    bgzf    = function(x, f) saveRDS_bgzf(x, f),
    zran    = function(x, f) saveRDS(x, f, compress = "gzip"),
    bzip2   = function(x, f) saveRDS(x, f, compress = "bzip2"),
    blockxz = function(x, f) saveRDS_blockxz(x, f, block_size = 65536)
  )

  verify_index <- function(idx, tag) {
    expect_identical(rdsi_extract_objs(idx, "/empty")[[1L]], character(0), info = paste(tag, "empty"))
    expect_error(rdsi_extract_slice(idx, "/empty", 1L, 1L), info = paste(tag, "empty oob"))
    for (chk in slice_checks) {
      for (st in chk$starts) {
        n_use <- min(chk$n, length(chk$orig) - st + 1L)
        expect_identical(
          rdsi_extract_slice(idx, chk$path, st, n_use)[[1L]],
          chk$orig[seq.int(st, length.out = n_use)],
          info = paste(tag, chk$path, "start", st, "n", n_use)
        )
      }
    }
  }

  for (fmt in names(writers)) {
    with_temp_file(".rds", function(f) {
      writers[[fmt]](obj, f)
      idx_mem <- indexRDS(f)
      verify_index(idx_mem, paste(fmt, "mem"))
      expect_identical(
        rdsi_extract_objs(idx_mem, "/tail|/one_str|/mixed"),
        list(obj$tail, obj$one_str, obj$mixed),
        info = paste(fmt, "out-of-order | objs")
      )
      expect_identical(
        rdsi_extract_slice(idx_mem, "/big|/s_10001|/s_9999", 5L, 3L),
        list(s_big[5:7], s_10001[5:7], s_9999[5:7]),
        info = paste(fmt, "out-of-order | slice")
      )
      with_temp_file(".rdsi", function(idx_f) {
        rdsi_save_index(idx_mem, idx_f)
        idx_ld <- rdsi_load_index(f, idx_f)
        verify_index(idx_ld, paste(fmt, "reloaded"))
      })
    })
  }
})
