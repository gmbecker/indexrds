#!/usr/bin/env Rscript
# Batched extraction verifier: runs extracttest across extract_cases.tsv in one R session.

args <- commandArgs(trailingOnly = TRUE)
cases_file <- if (length(args) >= 1L) args[1L] else "src/src_tests/extract_cases.tsv"
extract_bin <- if (length(args) >= 2L) args[2L] else "./src/src_tests/bin/extracttest"
out_tmp <- if (length(args) >= 3L) args[3L] else "src/src_tests/bin/extracted_tmp.rds"

cases <- read.delim(
  cases_file,
  sep = "\t",
  header = FALSE,
  quote = "",
  comment.char = "#",
  col.names = c("file", "rdsipath", "r_expr", "chunk", "mode"),
  stringsAsFactors = FALSE
)

cache <- new.env(parent = emptyenv())
load_fixture <- function(path) {
  if (!exists(path, envir = cache, inherits = FALSE)) {
    val <- if (grepl("\\.rdata$", path, ignore.case = TRUE)) {
      e <- new.env(parent = emptyenv())
      load(path, envir = e)
      e
    } else {
      readRDS(path)
    }
    assign(path, val, envir = cache)
  }
  get(path, envir = cache, inherits = FALSE)
}

passed <- 0L
failed <- 0L

for (i in seq_len(nrow(cases))) {
  f <- cases$file[i]
  p <- cases$rdsipath[i]
  expr <- cases$r_expr[i]
  chunk <- as.character(cases$chunk[i])
  mode <- cases$mode[i]

  rc <- system2(extract_bin, c(f, p, out_tmp, chunk))
  if (rc != 0L) {
    cat(sprintf("[FAIL] extract %-32s (chunk=%-4s) C extraction failed (rc=%d)\n", p, chunk, rc))
    failed <- failed + 1L
    next
  }

  orig <- load_fixture(f)
  got <- tryCatch(readRDS(out_tmp), error = function(e) e)
  exp <- eval(parse(text = expr), envir = list(orig = orig))

  ok <- FALSE
  if (!inherits(got, "error")) {
    if (mode == "identical") {
      ok <- identical(got, exp)
    } else if (mode == "env") {
      ok <- is.environment(got) &&
        identical(as.list(got, all.names = TRUE), as.list(exp, all.names = TRUE))
    } else if (mode == "fn") {
      ok <- is.function(got) &&
        identical(formals(got), formals(exp)) &&
        identical(got(10), exp(10))
    }
  }

  if (ok) {
    cat(sprintf("[PASS] extract %-32s (chunk=%-4s) verified in R\n", p, chunk))
    passed <- passed + 1L
  } else {
    cat(sprintf("[FAIL] extract %-32s (chunk=%-4s) R value mismatch\n", p, chunk))
    try(str(got), silent = TRUE)
    try(str(exp), silent = TRUE)
    failed <- failed + 1L
  }
}

unlink(out_tmp)
cat(sprintf("Extract summary: %d passed, %d failed\n", passed, failed))
if (failed > 0L) quit(status = 1L)
