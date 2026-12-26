#!/usr/bin/env Rscript
# Generate duplicate-name test fixture under src/src_tests/data/.

data_dir <- "src/src_tests/data"
dir.create(data_dir, recursive = TRUE, showWarnings = FALSE)

out_path <- file.path(data_dir, "dup_names.rds")

# Top-level list covering:
#   1..4:  duplicate plain names ("a", "b", "a", "a") -> dup_name_pos 1, 0, 2, 3
#   5..6:  duplicate quoted names ("a b", "a b") -> dup_name_pos 1, 2
#   7:     nested container "sub" whose own "a" is unique -> dup_name_pos 0
#   8..10: empty "" duplicates + NA name -> dup_name_pos 1, 2, 0
#   11:    larger container (40 elements) with scattered duplicates to exercise hash growth
big <- as.list(seq_len(40L))
big_names <- sprintf("k%02d", seq_len(40L))
big_names[c(2L, 17L, 39L)] <- "dup_big"
big_names[c(5L, 25L)] <- "other_dup"
names(big) <- big_names

b_val <- 2L
attr(b_val, "plain_attr") <- "ok"
attr(b_val, "a'b\"c") <- "both_quotes"

obj <- list(
  1L,
  b_val,
  3L,
  4L,
  5L,
  6L,
  list(a = 10L, b = 20L),
  8L,
  9L,
  10L,
  big
)
names(obj) <- c("a", "b", "a", "a", "a b", "a b", "sub", "", "", NA_character_, "big")

saveRDS(obj, out_path, compress = FALSE)
