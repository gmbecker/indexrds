#include "indexrds.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef enum {
  CLI_OK = 0,
  CLI_FAIL = 1,
  CLI_USAGE = 2
} cli_exit_t;

typedef enum {
  PROBE_FRESH = 0,
  PROBE_MISSING = 1,
  PROBE_UNREADABLE = 2,
  PROBE_STALE = 3
} cli_probe_t;

typedef struct {
  const char *rds_path;
  const char *rdsi_path;
  char *owned_rdsi_path;
  rdsi_index_t *index;
} cli_ctx_t;

static void cli_ctx_free(cli_ctx_t *ctx) {
  free_rdsi_index(ctx->index);
  ctx->index = NULL;
  free(ctx->owned_rdsi_path);
  ctx->owned_rdsi_path = NULL;
  ctx->rdsi_path = NULL;
}

static int parse_u32(const char *s, uint32_t *out) {
  if (!s || s[0] == '\0' || s[0] == '-')
    return -1;
  errno = 0;
  char *end = NULL;
  unsigned long val = strtoul(s, &end, 10);
  if (errno != 0 || end == s || *end != '\0' || val > UINT32_MAX)
    return -1;
  *out = (uint32_t)val;
  return 0;
}

static int parse_u64(const char *s, uint64_t *out) {
  if (!s || s[0] == '\0' || s[0] == '-')
    return -1;
  errno = 0;
  char *end = NULL;
  unsigned long long val = strtoull(s, &end, 10);
  if (errno != 0 || end == s || *end != '\0')
    return -1;
  *out = (uint64_t)val;
  return 0;
}

static int cli_ctx_init_paths(cli_ctx_t *ctx, const char *rds_path,
                              const char *rdsi_arg) {
  ctx->rds_path = rds_path;
  if (rdsi_arg) {
    ctx->rdsi_path = rdsi_arg;
    return 0;
  }
  size_t need = strlen(rds_path) + strlen(".rdsi") + 1;
  ctx->owned_rdsi_path = (char *)malloc(need);
  if (!ctx->owned_rdsi_path) {
    fprintf(stderr, "Error: out of memory\n");
    return -1;
  }
  snprintf(ctx->owned_rdsi_path, need, "%s.rdsi", rds_path);
  ctx->rdsi_path = ctx->owned_rdsi_path;
  return 0;
}

/* Attempt to read and freshness-check an existing .rdsi sidecar.
 * On PROBE_FRESH, *index_out receives the loaded index (caller owns it).
 * Otherwise *index_out is NULL and *rc_out records the underlying rdsi_return_t. */
static cli_probe_t cli_probe_index(const char *rdsi_path, const char *rds_path,
                                   rdsi_index_t **index_out,
                                   rdsi_return_t *rc_out) {
  *index_out = NULL;
  *rc_out = RDSI_SUCCESS;

  FILE *fp = fopen(rdsi_path, "rb");
  if (!fp)
    return PROBE_MISSING;

  rdsi_index_t *loaded = NULL;
  rdsi_return_t rc = read_rdsi_file(fp, rds_path, &loaded);
  fclose(fp);
  if (rc != RDSI_SUCCESS || !loaded) {
    free_rdsi_index(loaded);
    *rc_out = (rc != RDSI_SUCCESS) ? rc : RDSI_FORMAT_ERR;
    return PROBE_UNREADABLE;
  }

  rdsi_return_t fresh = rdsi_index_freshness(loaded);
  if (fresh != RDSI_SUCCESS) {
    free_rdsi_index(loaded);
    *rc_out = fresh;
    return PROBE_STALE;
  }

  *index_out = loaded;
  return PROBE_FRESH;
}

static rdsi_index_t *cli_build_index(const char *rds_path, offset zran_span) {
  rdsi_input_t *stream = create_rdsi_stream(rds_path, raw, zran_span);
  if (!stream) {
    fprintf(stderr, "Error: could not open '%s'\n", rds_path);
    return NULL;
  }
  rdsi_index_t *index = build_rdsi_index(stream);
  free_rdsi_input(stream);
  if (!index || index->first_error.err_code != RDSI_SUCCESS) {
    rdsi_return_t rc = index ? index->first_error.err_code : RDSI_MEM_ERR;
    fprintf(stderr, "Error: indexing '%s' failed (%s)\n", rds_path,
            rdsi_strerror(rc));
    free_rdsi_index(index);
    return NULL;
  }
  return index;
}

static int cli_save_index(rdsi_index_t *index, const char *rdsi_path,
                          int warn_only) {
  const char *sev = warn_only ? "Warning" : "Error";
  FILE *fp = fopen(rdsi_path, "wb");
  if (!fp) {
    fprintf(stderr, "%s: could not write index '%s': %s\n", sev, rdsi_path,
            strerror(errno));
    return -1;
  }
  rdsi_return_t wrc = write_rdsi_file(index, fp);
  int close_rc = fclose(fp);
  if (wrc != RDSI_SUCCESS || close_rc != 0) {
    rdsi_return_t err = (wrc != RDSI_SUCCESS) ? wrc : RDSI_WRITE_ERR;
    fprintf(stderr, "%s: writing index '%s' failed (%s)\n", sev, rdsi_path,
            rdsi_strerror(err));
    return -1;
  }
  return 0;
}

static int cli_ctx_open(cli_ctx_t *ctx, const char *rds_path,
                        const char *rdsi_arg, int write_cache, int quiet) {
  if (cli_ctx_init_paths(ctx, rds_path, rdsi_arg) != 0)
    return -1;

  rdsi_return_t probe_rc = RDSI_SUCCESS;
  cli_probe_t st =
      cli_probe_index(ctx->rdsi_path, ctx->rds_path, &ctx->index, &probe_rc);
  if (st == PROBE_FRESH)
    return 0;

  if (!quiet) {
    if (st == PROBE_MISSING && rdsi_arg) {
      fprintf(stderr, "Note: could not open index '%s', rebuilding.\n",
              ctx->rdsi_path);
    } else if (st == PROBE_UNREADABLE) {
      fprintf(stderr, "Note: failed to read index '%s' (%s), rebuilding.\n",
              ctx->rdsi_path, rdsi_strerror(probe_rc));
    } else if (st == PROBE_STALE) {
      fprintf(stderr, "Note: index '%s' is stale (%s), rebuilding.\n",
              ctx->rdsi_path, rdsi_strerror(probe_rc));
    }
  }

  ctx->index = cli_build_index(ctx->rds_path, 0);
  if (!ctx->index)
    return -1;

  if (write_cache) {
    cli_save_index(ctx->index, ctx->rdsi_path, 1);
  }
  return 0;
}

/* =========================================================================
 * Subcommand: inspect (alias: str)
 * ========================================================================= */
static void usage_inspect(const char *prog) {
  fprintf(stderr,
          "Usage: %s inspect [-d max_depth] [-k max_kids] [-i index.rdsi] [-p rdsipath] [-w] <file.rds>\n"
          "\n"
          "Options:\n"
          "  -d N     Maximum nesting depth to print (default: 4)\n"
          "  -k N     Maximum children per node, 0 for unlimited (default: 50)\n"
          "  -i PATH  Path to .rdsi index file (default: <file.rds>.rdsi if present)\n"
          "  -p PATH  RDSI-Path expression selecting element(s) to print\n"
          "  -w       Write .rdsi index file after building\n"
          "  -h       Show this help message\n",
          prog);
}

static int run_inspect(rdsi_index_t *index, const char *rdsipath,
                       uint32_t max_depth, uint32_t max_kids) {
  rdsi_string_pool_t out_buf = {0};
  rdsi_return_t rc =
      str_lite_rdsipath(index, rdsipath, max_depth, max_kids, &out_buf);
  if (rc != RDSI_SUCCESS) {
    fprintf(stderr, "Error: applying RDSI-Path '%s' failed (%s)\n",
            rdsipath ? rdsipath : "/", rdsi_strerror(rc));
    rdsi_pool_free(&out_buf);
    return CLI_FAIL;
  }
  if (out_buf.pool_nbytes > 0) {
    fwrite(out_buf.pool, 1, (size_t)out_buf.pool_nbytes, stdout);
  }
  rdsi_pool_free(&out_buf);
  return CLI_OK;
}

static int cmd_inspect(const char *prog, int argc, char **argv) {
  uint32_t max_depth = 4;
  uint32_t max_kids = 50;
  const char *rdsi_arg = NULL;
  const char *rdsipath_arg = NULL;
  int write_cache = 0;

  int opt;
  while ((opt = getopt(argc, argv, "d:k:i:p:wh")) != -1) {
    switch (opt) {
    case 'd':
      if (parse_u32(optarg, &max_depth) != 0) {
        fprintf(stderr, "Error: invalid -d value '%s'\n", optarg);
        return CLI_USAGE;
      }
      break;
    case 'k':
      if (parse_u32(optarg, &max_kids) != 0) {
        fprintf(stderr, "Error: invalid -k value '%s'\n", optarg);
        return CLI_USAGE;
      }
      break;
    case 'i':
      rdsi_arg = optarg;
      break;
    case 'p':
      rdsipath_arg = optarg;
      break;
    case 'w':
      write_cache = 1;
      break;
    case 'h':
      usage_inspect(prog);
      return CLI_OK;
    default:
      usage_inspect(prog);
      return CLI_USAGE;
    }
  }

  if (optind + 1 != argc) {
    usage_inspect(prog);
    return CLI_USAGE;
  }

  cli_ctx_t ctx = {0};
  if (cli_ctx_open(&ctx, argv[optind], rdsi_arg, write_cache, 0) != 0) {
    cli_ctx_free(&ctx);
    return CLI_FAIL;
  }
  int status = run_inspect(ctx.index, rdsipath_arg, max_depth, max_kids);
  cli_ctx_free(&ctx);
  return status;
}

/* =========================================================================
 * Subcommand: paths
 * ========================================================================= */
static void usage_paths(const char *prog) {
  fprintf(stderr,
          "Usage: %s paths [-p rdsipath] [-d max_depth] [-r] [-q] [-c] [-i index.rdsi] [-w] <file.rds>\n"
          "\n"
          "Options:\n"
          "  -p PATH  RDSI-Path expression to resolve / start listing from\n"
          "  -d N     Max descent depth from match (default: 0 with -p, unlimited without)\n"
          "  -r       Recurse without depth limit (overrides -d)\n"
          "  -q       Quiet mode: suppress stdout, set exit code only (0=found, 1=none)\n"
          "  -c       Print only the number of matching paths\n"
          "  -i PATH  Path to .rdsi index file (default: <file.rds>.rdsi if present)\n"
          "  -w       Write .rdsi index file after building\n"
          "  -h       Show this help message\n"
          "\n"
          "Exit status: 0 if >= 1 path matched, 1 if 0 paths matched, 2 on error.\n",
          prog);
}

static int run_paths(rdsi_index_t *index, const char *rdsipath,
                     uint32_t max_depth, int quiet, int count_only) {
  rdsi_string_pool_t pool = {0};
  rdsi_return_t rc = rdsi_all_elt_paths(index, rdsipath, max_depth, &pool);
  if (rc != RDSI_SUCCESS) {
    fprintf(stderr, "Error: applying RDSI-Path '%s' failed (%s)\n",
            rdsipath ? rdsipath : "/", rdsi_strerror(rc));
    rdsi_pool_free(&pool);
    return CLI_USAGE;
  }

  uint64_t n_paths = 0;
  int64_t start = 0;
  for (int64_t pos = 0; pos < pool.pool_nbytes; pos++) {
    if (pool.pool[pos] == '\0') {
      n_paths += 1;
      if (!quiet && !count_only) {
        fwrite(pool.pool + start, 1, (size_t)(pos - start), stdout);
        fputc('\n', stdout);
      }
      start = pos + 1;
    }
  }
  if (count_only && !quiet) {
    printf("%llu\n", (unsigned long long)n_paths);
  }

  rdsi_pool_free(&pool);
  return (n_paths > 0) ? CLI_OK : CLI_FAIL;
}

static int cmd_paths(const char *prog, int argc, char **argv) {
  const char *rdsipath_arg = NULL;
  const char *rdsi_arg = NULL;
  uint32_t max_depth = UINT32_MAX;
  int depth_set = 0;
  int recurse = 0;
  int quiet = 0;
  int count_only = 0;
  int write_cache = 0;

  int opt;
  while ((opt = getopt(argc, argv, "p:d:rqci:wh")) != -1) {
    switch (opt) {
    case 'p':
      rdsipath_arg = optarg;
      break;
    case 'd':
      if (parse_u32(optarg, &max_depth) != 0) {
        fprintf(stderr, "Error: invalid -d value '%s'\n", optarg);
        return CLI_USAGE;
      }
      depth_set = 1;
      break;
    case 'r':
      recurse = 1;
      break;
    case 'q':
      quiet = 1;
      break;
    case 'c':
      count_only = 1;
      break;
    case 'i':
      rdsi_arg = optarg;
      break;
    case 'w':
      write_cache = 1;
      break;
    case 'h':
      usage_paths(prog);
      return CLI_OK;
    default:
      usage_paths(prog);
      return CLI_USAGE;
    }
  }

  if (optind + 1 != argc) {
    usage_paths(prog);
    return CLI_USAGE;
  }

  if (recurse) {
    max_depth = UINT32_MAX;
  } else if (!depth_set && rdsipath_arg) {
    max_depth = 0;
  }

  cli_ctx_t ctx = {0};
  if (cli_ctx_open(&ctx, argv[optind], rdsi_arg, write_cache, quiet) != 0) {
    cli_ctx_free(&ctx);
    return CLI_USAGE;
  }
  int status = run_paths(ctx.index, rdsipath_arg, max_depth, quiet, count_only);
  cli_ctx_free(&ctx);
  return status;
}

/* =========================================================================
 * Subcommand: extract
 * ========================================================================= */
static void usage_extract(const char *prog) {
  fprintf(stderr,
          "Usage: %s extract -p <rdsipath> -o <out.rds|-> [-u] [-i index.rdsi] [-w] <file.rds>\n"
          "\n"
          "Options:\n"
          "  -p PATH  RDSI-Path expression selecting object(s) to extract (required)\n"
          "  -o PATH  Output .rds file path, or '-' for stdout (required)\n"
          "  -u       Unwrap single match (write object directly instead of a list;\n"
          "           exits 1 if 0 matches, 2 if >1 matches)\n"
          "  -i PATH  Path to .rdsi index file (default: <file.rds>.rdsi if present)\n"
          "  -w       Write .rdsi index file after building\n"
          "  -h       Show this help message\n",
          prog);
}

static int write_extracted(rdsi_index_t *index, const char *rds_path,
                           const rdsi_matchset_t *matches, const char *out_arg,
                           int unwrap) {
  rdsi_input_t *stream =
      create_rdsi_stream(rds_path, index->header.seek_mode, 0);
  if (!stream) {
    fprintf(stderr, "Error: could not open '%s' for extraction\n", rds_path);
    return CLI_FAIL;
  }

  rdsi_extractor_t extractor = {0};
  rdsi_return_t rc;
  if (unwrap) {
    rc = init_extractor(index, stream, matches->elt_idxs[0], &extractor);
  } else {
    rc = init_extractor_multi(index, stream, matches->elt_idxs,
                              matches->elts.n_used, &extractor);
  }
  if (rc != RDSI_SUCCESS) {
    fprintf(stderr, "Error: initializing extractor failed (%s)\n",
            rdsi_strerror(rc));
    free_extractor(&extractor);
    free_rdsi_input(stream);
    return CLI_FAIL;
  }

  if (strcmp(out_arg, "-") == 0) {
    rc = rdsi_write_subobj_fp(&extractor, stdout);
  } else {
    rc = rdsi_write_subobj_file(&extractor, out_arg);
  }
  free_extractor(&extractor);
  free_rdsi_input(stream);

  if (rc != RDSI_SUCCESS) {
    fprintf(stderr, "Error: writing extracted RDS to '%s' failed (%s)\n",
            out_arg, rdsi_strerror(rc));
    return CLI_FAIL;
  }
  return CLI_OK;
}

static int run_extract(rdsi_index_t *index, const char *rds_path,
                       const char *rdsipath, const char *out_arg, int unwrap) {
  rdsi_matchset_t matches = {0};
  rdsi_return_t rc = apply_rdsipath(index, rdsipath, &matches);
  if (rc != RDSI_SUCCESS) {
    fprintf(stderr, "Error: applying RDSI-Path '%s' failed (%s)\n", rdsipath,
            rdsi_strerror(rc));
    free(matches.elt_idxs);
    return CLI_USAGE;
  }

  int status = CLI_OK;
  if (unwrap && matches.elts.n_used != 1) {
    if (matches.elts.n_used == 0) {
      fprintf(stderr, "Error: RDSI-Path '%s' matched 0 elements\n", rdsipath);
      status = CLI_FAIL;
    } else {
      fprintf(stderr,
              "Error: -u requires exactly 1 match, but '%s' matched %u elements\n",
              rdsipath, matches.elts.n_used);
      status = CLI_USAGE;
    }
  } else {
    status = write_extracted(index, rds_path, &matches, out_arg, unwrap);
  }

  free(matches.elt_idxs);
  return status;
}

static int cmd_extract(const char *prog, int argc, char **argv) {
  const char *rdsipath_arg = NULL;
  const char *out_arg = NULL;
  const char *rdsi_arg = NULL;
  int unwrap = 0;
  int write_cache = 0;

  int opt;
  while ((opt = getopt(argc, argv, "p:o:ui:wh")) != -1) {
    switch (opt) {
    case 'p':
      rdsipath_arg = optarg;
      break;
    case 'o':
      out_arg = optarg;
      break;
    case 'u':
      unwrap = 1;
      break;
    case 'i':
      rdsi_arg = optarg;
      break;
    case 'w':
      write_cache = 1;
      break;
    case 'h':
      usage_extract(prog);
      return CLI_OK;
    default:
      usage_extract(prog);
      return CLI_USAGE;
    }
  }

  if (!rdsipath_arg || !out_arg || optind + 1 != argc) {
    usage_extract(prog);
    return CLI_USAGE;
  }

  cli_ctx_t ctx = {0};
  if (cli_ctx_open(&ctx, argv[optind], rdsi_arg, write_cache, 0) != 0) {
    cli_ctx_free(&ctx);
    return CLI_FAIL;
  }
  int status =
      run_extract(ctx.index, ctx.rds_path, rdsipath_arg, out_arg, unwrap);
  cli_ctx_free(&ctx);
  return status;
}

/* =========================================================================
 * Subcommand: index
 * ========================================================================= */
static void usage_index(const char *prog) {
  fprintf(stderr,
          "Usage: %s index [-o index.rdsi] [-s zran_span] [-c] [-f] [-q] <file.rds>\n"
          "\n"
          "Options:\n"
          "  -o PATH   Output/check .rdsi path (default: <file.rds>.rdsi)\n"
          "  -s BYTES  ZRAN checkpoint span in bytes for gzip files (0 = default 1MB)\n"
          "  -c        Check freshness of existing .rdsi only (0=fresh, 1=stale/missing)\n"
          "  -f        Force rebuild even if existing .rdsi is already fresh\n"
          "  -q        Quiet mode: suppress status messages\n"
          "  -h        Show this help message\n",
          prog);
}

static int run_index_check(const cli_ctx_t *ctx, int quiet) {
  rdsi_index_t *loaded = NULL;
  rdsi_return_t probe_rc = RDSI_SUCCESS;
  cli_probe_t st =
      cli_probe_index(ctx->rdsi_path, ctx->rds_path, &loaded, &probe_rc);
  free_rdsi_index(loaded);

  if (st == PROBE_FRESH) {
    if (!quiet)
      printf("Fresh: %s\n", ctx->rdsi_path);
    return CLI_OK;
  }
  if (!quiet) {
    if (st == PROBE_MISSING) {
      fprintf(stderr, "Missing index: %s\n", ctx->rdsi_path);
    } else if (st == PROBE_UNREADABLE) {
      fprintf(stderr, "Invalid index '%s' (%s)\n", ctx->rdsi_path,
              rdsi_strerror(probe_rc));
    } else {
      fprintf(stderr, "Stale index '%s' (%s)\n", ctx->rdsi_path,
              rdsi_strerror(probe_rc));
    }
  }
  return CLI_FAIL;
}

static int run_index_build(cli_ctx_t *ctx, offset zran_span, int force,
                           int quiet) {
  if (!force) {
    rdsi_index_t *existing = NULL;
    rdsi_return_t probe_rc = RDSI_SUCCESS;
    cli_probe_t st =
        cli_probe_index(ctx->rdsi_path, ctx->rds_path, &existing, &probe_rc);
    free_rdsi_index(existing);
    if (st == PROBE_FRESH) {
      if (!quiet)
        printf("Up to date: %s\n", ctx->rdsi_path);
      return CLI_OK;
    }
  }

  ctx->index = cli_build_index(ctx->rds_path, zran_span);
  if (!ctx->index)
    return CLI_FAIL;
  if (cli_save_index(ctx->index, ctx->rdsi_path, 0) != 0)
    return CLI_FAIL;
  if (!quiet)
    printf("Wrote %s\n", ctx->rdsi_path);
  return CLI_OK;
}

static int cmd_index(const char *prog, int argc, char **argv) {
  const char *out_arg = NULL;
  uint64_t zran_span = 0;
  int check_only = 0;
  int force = 0;
  int quiet = 0;

  int opt;
  while ((opt = getopt(argc, argv, "o:s:cfqh")) != -1) {
    switch (opt) {
    case 'o':
      out_arg = optarg;
      break;
    case 's':
      if (parse_u64(optarg, &zran_span) != 0) {
        fprintf(stderr, "Error: invalid -s value '%s'\n", optarg);
        return CLI_USAGE;
      }
      break;
    case 'c':
      check_only = 1;
      break;
    case 'f':
      force = 1;
      break;
    case 'q':
      quiet = 1;
      break;
    case 'h':
      usage_index(prog);
      return CLI_OK;
    default:
      usage_index(prog);
      return CLI_USAGE;
    }
  }

  if (optind + 1 != argc) {
    usage_index(prog);
    return CLI_USAGE;
  }

  cli_ctx_t ctx = {0};
  if (cli_ctx_init_paths(&ctx, argv[optind], out_arg) != 0) {
    cli_ctx_free(&ctx);
    return CLI_USAGE;
  }

  int status;
  if (check_only) {
    status = run_index_check(&ctx, quiet);
  } else {
    status = run_index_build(&ctx, (offset)zran_span, force, quiet);
  }
  cli_ctx_free(&ctx);
  return status;
}

/* =========================================================================
 * Subcommand dispatch
 * ========================================================================= */
typedef int (*cli_handler_fn)(const char *prog, int argc, char **argv);

typedef struct {
  const char *name;
  const char *alias;
  const char *summary;
  cli_handler_fn fn;
} cli_subcmd_t;

static const cli_subcmd_t CLI_SUBCMDS[] = {
    {"inspect", "str",
     "Print str()-style structure summary of an RDS/RData file (alias: str)",
     cmd_inspect},
    {"paths", NULL, "List, resolve, or test existence of RDSI-Path matches",
     cmd_paths},
    {"extract", NULL,
     "Extract RDSI-Path match(es) into a valid standalone .rds file",
     cmd_extract},
    {"index", NULL, "Build, save, or check freshness of a .rdsi sidecar index",
     cmd_index},
};

static const size_t N_CLI_SUBCMDS =
    sizeof(CLI_SUBCMDS) / sizeof(CLI_SUBCMDS[0]);

static void usage_main(const char *prog) {
  fprintf(stderr, "Usage: %s <subcommand> [options] <file.rds>\n\nSubcommands:\n",
          prog);
  for (size_t i = 0; i < N_CLI_SUBCMDS; i++) {
    fprintf(stderr, "  %-9s %s\n", CLI_SUBCMDS[i].name, CLI_SUBCMDS[i].summary);
  }
  fprintf(stderr, "\nRun '%s <subcommand> -h' for subcommand-specific options.\n",
          prog);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    usage_main(argv[0]);
    return CLI_USAGE;
  }

  const char *subcmd = argv[1];
  if (strcmp(subcmd, "-h") == 0 || strcmp(subcmd, "--help") == 0 ||
      strcmp(subcmd, "help") == 0) {
    usage_main(argv[0]);
    return CLI_OK;
  }

  for (size_t i = 0; i < N_CLI_SUBCMDS; i++) {
    if (strcmp(subcmd, CLI_SUBCMDS[i].name) == 0 ||
        (CLI_SUBCMDS[i].alias && strcmp(subcmd, CLI_SUBCMDS[i].alias) == 0)) {
      return CLI_SUBCMDS[i].fn(argv[0], argc - 1, argv + 1);
    }
  }

  fprintf(stderr, "Error: unknown subcommand '%s'\n\n", subcmd);
  usage_main(argv[0]);
  return CLI_USAGE;
}
