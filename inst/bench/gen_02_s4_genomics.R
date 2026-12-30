# Case 2: Genomics / Bioconductor-style S4 container (~245 MB uncompressed at scale = 1)
# Large dense assay matrices (25,000 genes x 600 * scale samples) + colData/rowData + metadata

gen_02_s4_genomics <- function(file, scale = 1.0, force = FALSE) {
  if (!isTRUE(force) && all(file.exists(bench_variant_paths(file)))) {
    cat(sprintf("Skipping existing %s (all variants present)\n", basename(file)))
    return(invisible(NULL))
  }
  set.seed(202L)

  if (!methods::isClass("MockSummarizedExperiment")) {
    methods::setClass(
      "MockSummarizedExperiment",
      slots = list(
        assays = "list",
        colData = "data.frame",
        rowData = "data.frame",
        metadata = "list"
      )
    )
  }

  n_genes <- 25000L
  n_samples <- max(4L, as.integer(round(600 * scale)))

  counts <- matrix(
    rpois(n_genes * n_samples, lambda = 20),
    nrow = n_genes, ncol = n_samples
  )
  storage.mode(counts) <- "integer"

  logcounts <- matrix(
    rnorm(n_genes * n_samples, mean = 3, sd = 1.5),
    nrow = n_genes, ncol = n_samples
  )

  norm_sub <- matrix(
    rnorm(n_genes * (n_samples %/% 2L)),
    nrow = n_genes, ncol = n_samples %/% 2L
  )

  col_data <- data.frame(
    sample_id = sprintf("SMP_%04d", seq_len(n_samples)),
    donor_id = sprintf("DNR_%03d", sample.int(120L, n_samples, replace = TRUE)),
    condition = factor(sample(c("Control", "Treated", "Resistant"), n_samples, replace = TRUE)),
    batch = factor(sample(paste0("B", 1:8), n_samples, replace = TRUE)),
    lib_size = sample.int(5e7L, n_samples, replace = TRUE),
    mito_pct = runif(n_samples, 0.01, 0.15),
    rin_score = runif(n_samples, 6.5, 9.8),
    qc_pass = sample(c(TRUE, FALSE), n_samples, replace = TRUE, prob = c(0.95, 0.05)),
    stringsAsFactors = FALSE
  )

  row_data <- data.frame(
    gene_id = sprintf("ENSG%011d", seq_len(n_genes)),
    symbol = sprintf("GENE_%05d", seq_len(n_genes)),
    chr = factor(sample(c(paste0("chr", 1:22), "chrX", "chrY"), n_genes, replace = TRUE)),
    start = sample.int(2e8L, n_genes, replace = TRUE),
    gc_content = runif(n_genes, 0.3, 0.7),
    biotype = factor(sample(c("protein_coding", "lncRNA", "miRNA", "pseudogene"),
                            n_genes, replace = TRUE, prob = c(0.65, 0.2, 0.05, 0.1))),
    stringsAsFactors = FALSE
  )

  meta <- list(
    study_id = "STUDY_RNASEQ_2026_01",
    organism = "Homo sapiens",
    genome_build = "GRCh38.p14",
    pipeline = list(
      aligner = "STAR-2.7.11b",
      quantifier = "featureCounts-2.0.6",
      normalization = "logNormCounts"
    ),
    n_genes = n_genes,
    n_samples = n_samples
  )

  se <- methods::new(
    "MockSummarizedExperiment",
    assays = list(counts = counts, logcounts = logcounts, norm = norm_sub),
    colData = col_data,
    rowData = row_data,
    metadata = meta
  )

  write_bench_rds(se, file, force = force)
}
