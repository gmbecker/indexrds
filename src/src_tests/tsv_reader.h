#ifndef RDSI_TSV_READER_H
#define RDSI_TSV_READER_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Consume the TSV header line (first non-empty, non-comment line). */
static inline void tsv_skip_header(FILE *fp, char *buf, size_t buf_sz) {
    while (fgets(buf, (int)buf_sz, fp) != NULL) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            len--;
            buf[len] = '\0';
        }
        if (len > 0 && buf[0] != '#') {
            return;
        }
    }
}

/* Read the next non-empty, non-comment ('#') line from fp into buf, strip
 * trailing CR/LF, and split in-place on '\t' into cols[0..max_cols-1].
 * Returns the number of columns parsed (> 0), or 0 on EOF. */
static inline int tsv_next_row(FILE *fp, char *buf, size_t buf_sz,
                               char **cols, int max_cols) {
    while (fgets(buf, (int)buf_sz, fp) != NULL) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            len--;
            buf[len] = '\0';
        }
        if (len == 0 || buf[0] == '#') {
            continue;
        }
        int ncols = 0;
        char *p = buf;
        while (ncols < max_cols) {
            cols[ncols] = p;
            ncols++;
            char *tab = strchr(p, '\t');
            if (!tab) {
                break;
            }
            *tab = '\0';
            p = tab + 1;
        }
        return ncols;
    }
    return 0;
}

/* Parse a comma-separated list of uint32_t element indices ("empty" -> 0).
 * Returns count parsed, or -1 on format/overflow error. */
static inline int tsv_parse_u32_list(const char *s, uint32_t *out, int max_n) {
    if (!s || strcmp(s, "empty") == 0) {
        return 0;
    }
    int n = 0;
    const char *p = s;
    while (*p != '\0') {
        if (n >= max_n) {
            return -1;
        }
        char *end = NULL;
        unsigned long val = strtoul(p, &end, 10);
        if (end == p || val > UINT32_MAX) {
            return -1;
        }
        out[n] = (uint32_t)val;
        n++;
        if (*end == ',') {
            p = end + 1;
        } else if (*end == '\0') {
            break;
        } else {
            return -1;
        }
    }
    return n;
}

#endif
