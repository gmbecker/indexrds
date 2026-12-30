source("helpers.R", local = TRUE)

## Rare & bytecode serialized SXPTYPE coverage
dots_env <- eval(
  quote({ f <- function(...) environment(); e <- f(1L, a = "two"); parent.env(e) <- baseenv(); e }),
  envir = new.env(parent = baseenv())
)
wr <- indexrds:::make_weak_ref(new.env(parent = emptyenv()), "wk_val")
extptr <- indexRDS(file.path(test_data_dir, "test.rds"))@index
attr(extptr, "tag_info") <- "yes"

bc_fn <- compiler::cmpfun(
  eval(parse(text = paste(
    "function(x) {",
    "  inner <- function(y) if (y > 0L) y + 1L else y - 1L",
    "  acc <- 0L; for (i in seq_len(x)) acc <- acc + inner(i) + inner(i); acc",
    "}", sep = "\n"), keep.source = TRUE), envir = baseenv()),
  options = list(optimize = 3L)
)
bc_fn2 <- compiler::cmpfun(
  eval(parse(text = "function(a = 1L, b = 2L) { f <- function(u = 1L) u + a + b; f(a) + f(b) }",
             keep.source = TRUE), envir = baseenv()),
  options = list(optimize = 3L)
)

sxp_obj <- list(
  pkg = as.environment("package:stats"), basens = asNamespace("base"),
  empty_env = emptyenv(), dots_env = dots_env, extptr = extptr,
  wr1 = wr, wr2 = wr, bc_fn = bc_fn, bc_fn2 = bc_fn2, tail = 99L
)

with_temp_file(".rds", function(f) {
  suppressWarnings(saveRDS(sxp_obj, f, compress = FALSE))
  idx <- indexRDS(f)

  type_cases <- list(
    pkg       = list(type = "PACKAGESXP",        check = function(x) identical(x, as.environment("package:stats"))),
    basens    = list(type = "BASENAMESPACE_SXP", check = function(x) identical(x, asNamespace("base"))),
    empty_env = list(type = "EMPTYENV_SXP",      check = function(x) identical(x, emptyenv())),
    extptr    = list(type = "EXTPTRSXP",         check = function(x) identical(typeof(x), "externalptr") && identical(attr(x, "tag_info"), "yes")),
    wr1       = list(type = "WEAKREFSXP",        check = function(x) identical(typeof(x), "weakref")),
    wr2       = list(type = "REFSXP",            check = function(x) identical(typeof(x), "weakref"))
  )
  invisible(lapply(names(type_cases), function(nm) {
    cs <- type_cases[[nm]]
    p <- paste0("/", nm)
    expect_true(rdsi_path_exists(paste0(p, "[@@type = '", cs$type, "']"), idx), info = paste(nm, "type"))
    expect_true(cs$check(rdsi_extract_objs(idx, p)[[1L]]), info = paste(nm, "extract"))
  }))

  got_dots <- rdsi_extract_objs(idx, "/dots_env")[[1L]]
  expect_true(is.environment(got_dots) && exists("...", envir = got_dots, inherits = FALSE))
  expect_identical(eval(quote(list(...)), envir = got_dots), list(1L, a = "two"))
  expect_error(indexrds:::make_weak_ref(1L, "v"))
  expect_identical(rdsi_extract_objs(idx, "/bc_fn")[[1L]](4L), bc_fn(4L))
  expect_identical(rdsi_extract_objs(idx, "/bc_fn2")[[1L]](3L, 5L), bc_fn2(3L, 5L))
  expect_identical(rdsi_extract_objs(idx, "/tail")[[1L]], 99L)
})

## PERSISTSXP via serialize(refhook = ...)
with_temp_file(".rds", function(f) {
  persist_key <- new.env(parent = emptyenv())
  con <- file(f, "wb")
  serialize(list(p = persist_key, tail = 42L), con,
            refhook = function(x) if (identical(x, persist_key)) "my_persist_token" else NULL)
  close(con)
  p_idx <- indexRDS(f)
  expect_true(rdsi_path_exists("/p[@@type = 'PERSISTSXP']", p_idx))
  expect_identical(rdsi_extract_objs(p_idx, "/tail")[[1L]], 42L)
})
