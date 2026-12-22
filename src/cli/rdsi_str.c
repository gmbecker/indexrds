#include "indexrds.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_usage(const char *prog) {
  fprintf(stderr,
          "Usage: %s [-d max_depth] [-k max_kids] [-i index.rdsi] [-p rdsipath] [-w] <file.rds>\n"
          "\n"
          "Options:\n"
          "  -d N     Maximum nesting depth to print (default: 4)\n"
          "  -k N     Maximum children per node, 0 for unlimited (default: 50)\n"
          "  -i PATH  Path to .rdsi index file (default: <file.rds>.rdsi if present)\n"
          "  -p PATH  RDSI-Path expression selecting root element(s) to print\n"
          "  -w       Write .rdsi index file after building\n"
          "  -h       Show this help message\n",
          prog);
}

static int parse_u32(const char *s, uint32_t *out) {
  if (!s || *s == '\0' || *s == '-')
    return -1;
  errno = 0;
  char *end = NULL;
  unsigned long val = strtoul(s, &end, 10);
  if (errno != 0 || end == s || *end != '\0' || val > UINT32_MAX)
    return -1;
  *out = (uint32_t)val;
  return 0;
}

static rdsi_index_t *try_load_index(const char *rdsi_path, const char *rds_path,
                                    int explicit_path) {
  FILE *fp = fopen(rdsi_path, "rb");
  if (!fp) {
    if (explicit_path) {
      fprintf(stderr, "Note: could not open index '%s', rebuilding.\n",
              rdsi_path);
    }
    return NULL;
  }

  rdsi_index_t *index = NULL;
  rdsi_return_t rc = read_rdsi_file(fp, rds_path, &index);
  fclose(fp);
  if (rc != RDSI_SUCCESS || !index) {
    fprintf(stderr, "Note: failed to read index '%s' (%s), rebuilding.\n",
            rdsi_path, rdsi_strerror(rc));
    free_rdsi_index(index);
    return NULL;
  }

  rdsi_return_t fresh = rdsi_index_freshness(index);
  if (fresh != RDSI_SUCCESS) {
    fprintf(stderr, "Note: index '%s' is stale (%s), rebuilding.\n",
            rdsi_path, rdsi_strerror(fresh));
    free_rdsi_index(index);
    return NULL;
  }
  return index;
}

int main(int argc, char **argv) {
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
        return 2;
      }
      break;
    case 'k':
      if (parse_u32(optarg, &max_kids) != 0) {
        fprintf(stderr, "Error: invalid -k value '%s'\n", optarg);
        return 2;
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
      print_usage(argv[0]);
      return 0;
    default:
      print_usage(argv[0]);
      return 2;
    }
  }

  if (optind >= argc || optind + 1 < argc) {
    print_usage(argv[0]);
    return 2;
  }

  const char *rds_path = argv[optind];
  char *default_rdsi = NULL;
  const char *rdsi_path = rdsi_arg;
  if (!rdsi_path) {
    size_t len = strlen(rds_path) + strlen(".rdsi") + 1;
    default_rdsi = (char *)malloc(len);
    if (!default_rdsi) {
      fprintf(stderr, "Error: out of memory\n");
      return 1;
    }
    snprintf(default_rdsi, len, "%s.rdsi", rds_path);
    rdsi_path = default_rdsi;
  }

  int built = 0;
  rdsi_index_t *index = try_load_index(rdsi_path, rds_path, rdsi_arg != NULL);
  // no existing rdsi file, (try to) build index from RDS
  if (!index) {
    rdsi_input_t *stream = create_rdsi_stream(rds_path, raw, 0);
    if (!stream) {
      fprintf(stderr, "Error: could not open '%s'\n", rds_path);
      free(default_rdsi);
      return 1;
    }
    index = build_rdsi_index(stream);
    free_rdsi_input(stream);
    if (!index || index->first_error.err_code != RDSI_SUCCESS) {
      rdsi_return_t rc = index ? index->first_error.err_code : RDSI_MEM_ERR;
      fprintf(stderr, "Error: indexing '%s' failed (%s)\n", rds_path,
              rdsi_strerror(rc));
      free_rdsi_index(index);
      free(default_rdsi);
      return 1;
    }
    built = 1;
  }

  if (built && write_cache) {
    FILE *fp = fopen(rdsi_path, "wb");
    if (!fp) {
      fprintf(stderr, "Warning: could not write index '%s': %s\n", rdsi_path,
              strerror(errno));
    } else {
      rdsi_return_t wrc = write_rdsi_file(index, fp);
      fclose(fp);
      if (wrc != RDSI_SUCCESS) {
        fprintf(stderr, "Warning: write_rdsi_file('%s') failed (%s)\n",
                rdsi_path, rdsi_strerror(wrc));
      }
    }
  }

  rdsi_string_pool_t out_buf = {0};
  rdsi_return_t rc =
      str_lite_rdsipath(index, rdsipath_arg, max_depth, max_kids, &out_buf);
  if (rc != RDSI_SUCCESS) {
    fprintf(stderr, "Error: applying RDSI-Path '%s' failed (%s)\n",
            rdsipath_arg ? rdsipath_arg : "/", rdsi_strerror(rc));
    rdsi_pool_free(&out_buf);
    free_rdsi_index(index);
    free(default_rdsi);
    return 1;
  }
  if (out_buf.pool_nbytes > 0) {
    fwrite(out_buf.pool, 1, (size_t)out_buf.pool_nbytes, stdout);
  }
  rdsi_pool_free(&out_buf);

  free_rdsi_index(index);
  free(default_rdsi);
  return 0;
}
