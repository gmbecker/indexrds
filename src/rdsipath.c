#include "indexrds.h"
#include <string.h>


// always returns RDSI_SUCCESS if end_ok
static rdsi_return_t eat_spaces(rdsipath_stream_t *stream, bool end_ok);

static rdsi_return_t check_predicate_end(rdsipath_stream_t *stream, rdsipath_chain_type_t *next_chain_op);

static rdsi_return_t consume_value(rdsipath_stream_t *stream, rdsipath_value_t *val, rdsipath_chain_type_t *next_chain_op);
// will grow stream->pred_table as needed
static rdsi_return_t add_predicate_to_table(rdsipath_stream_t *stream, rdsipath_predicate_t newpred, 
                            offset pred_idx);


static rdsi_return_t consume_predicate(rdsipath_stream_t *stream, offset *next_pred_idx,
                      rdsipath_chain_type_t chain_op,
                      rdsipath_chain_type_t *next_chain_op);

static rdsi_return_t parse_path_step(rdsipath_stream_t *stream, offset step_idx);

// names can have . or _ in them in R
bool is_name_char(char c) {
  return isalnum((unsigned char)c) || c == '_' || c == '.';
}

static inline char next_stream_char(rdsipath_stream_t *stream) { return stream->stream[stream->curpos]; }

// names can be surrouned by " or ' and then can have spaces in them
static inline bool is_quote_char(char c) { return c == '\'' || c == '"'; }
static rdsi_return_t consume_predicate_op(rdsipath_stream_t *stream, rdsipath_predicate_t *pred_buff);

void rdsipath_free_stream(rdsipath_stream_t *stream);
rdsipath_stream_t *rdsipath_stream_init_n(const char *path_str, size_t path_len) {
  bool bad = false;
  if (!path_str || path_len == 0) return NULL;
  rdsipath_stream_t *stream = (rdsipath_stream_t*)calloc(1, sizeof(rdsipath_stream_t));
  if (!stream) return NULL;
  stream->stream = calloc(path_len + 1, sizeof(char));
  if (!stream->stream) {free(stream); return NULL;}
  memcpy(stream->stream, path_str, path_len);
  stream->stream[path_len] = '\0'; // ensure we still have the null terminator
  stream->curpos = 0;
  stream->max_pos = path_len;
  stream->step_table = calloc(1, sizeof(rdsipath_step_t));
  if (!stream->step_table) bad = true;
  else stream->steps = (rdsi_table_extent_t){0, 1};
  stream->name_table = calloc(1, sizeof(rdsipath_name_t));
  if (!stream->name_table) bad = true;
  else stream->names = (rdsi_table_extent_t){0, 1};
  stream->pred_table = calloc(1, sizeof(rdsipath_predicate_t));
  if (!stream->pred_table) bad = true;
  else stream->preds = (rdsi_table_extent_t){0, 1};
  if (bad) { rdsipath_free_stream(stream); return NULL;}
  return stream;
}

rdsipath_stream_t *rdsipath_stream_init(const char* path_str) {
  if (!path_str) return NULL;
  return rdsipath_stream_init_n(path_str, strlen(path_str));
}

rdsi_return_t rdsipath_parse(rdsipath_stream_t *stream) {
  offset cur_idx = 0;
  RDSI_RET_ON_ERR(eat_spaces(stream, false));
  while (stream->curpos < stream->max_pos) {
    RDSI_RET_ON_ERR(parse_path_step(stream, cur_idx));
    cur_idx += 1;
  }
  (void) eat_spaces(stream, true);
  return RDSI_SUCCESS;
}

// safe even for corrupt partially initialized streams
void rdsipath_free_stream(rdsipath_stream_t *stream) {
  if (!stream) return;
  free(stream->stream);
  free(stream->step_table);
  free(stream->name_table);
  free(stream->pred_table);
  free(stream);
}
// return number of characters consumed, stream->curpos is updated in place
// out is populated in place
static offset consume_name(rdsipath_stream_t *stream,
                    rdsipath_name_t *out) {
                      if (stream->curpos >= stream->max_pos) return UINT64_MAX;
  offset startpos;
  int numats = 0;
  while (stream->curpos < stream->max_pos && next_stream_char(stream) == '@') {
    numats += 1;
    stream->curpos += 1;
  }
  if (numats == 1 && stream->curpos < stream->max_pos &&
      next_stream_char(stream) == '*') {
    out->start = stream->curpos;
    out->len = 1;
    out->num_ats = 1;
    out->quote_char = 0;
    out->type = RDSI_WILDCARD;
    stream->curpos += 1;
    return 1;
  }
  
  bool in_quote = false;
  char qchar = 0; // -Wmaybe-uninitialized
  if (is_quote_char(next_stream_char(stream))) {
    in_quote = true;
    qchar = next_stream_char(stream);
    stream->curpos += 1;
  }
  startpos = stream->curpos;
  while (stream->curpos < stream->max_pos && 
    ((in_quote && next_stream_char(stream) != qchar) ||
         is_name_char(next_stream_char(stream)))) {
    stream->curpos += 1;
  }
  if (numats > 2) {
    return UINT64_MAX;
  }
  out->start = startpos; // after @s and opening quote
  out->len = stream->curpos - startpos;  // length without quotes
  out->num_ats = (uint8_t) numats;
  out->quote_char = (uint8_t) qchar;
  out->type = RDSI_NAME;
  if (in_quote && (stream->curpos == stream->max_pos || stream->stream[stream->curpos] != qchar)) {
    return UINT64_MAX;
  } else if (!in_quote && stream->curpos == startpos) { // we didn't find any name (including "")
    return UINT64_MAX;
  } else {
    stream->curpos += (offset)in_quote; //consume closing quote
  }
   return (offset)(out->len);
}

static rdsi_return_t add_name_to_table(rdsipath_stream_t *stream, rdsipath_name_t new_name) {
  rdsi_return_t failure;
  RDSI_TABLE_PUSH(stream->name_table, stream->names, new_name, 256, failure);
  return failure;
}

static rdsi_return_t add_path_step(rdsipath_stream_t *stream, rdsipath_step_t new_step) {
  rdsi_return_t failure;
  RDSI_TABLE_PUSH(stream->step_table, stream->steps, new_step, 256, failure);
  return failure;
}

static rdsi_return_t parse_path_step(rdsipath_stream_t *stream, offset step_idx) {
  offset curpos = stream->curpos;
  const char *next2 = stream->stream + curpos;

  rdsipath_step_t new_step = {0};

  // consume axis
  if (strncmp(next2, "//", 2) == 0) {
    new_step.axis = DESCENDENT;
    curpos += 2;
  } else if (strncmp(next2, "/", 1) == 0) {
    new_step.axis = CHILD;
    curpos += 1;
  } else {
    return RDSI_FORMAT_ERR; // no axis
  }
  stream->curpos = curpos;
  // eat spaces (bare "/" is valid for root as the first step)
  bool root_end_ok = (step_idx == 0 && new_step.axis == CHILD);
  RDSI_RET_ON_ERR(eat_spaces(stream, root_end_ok));

  // might be updated by eat_spaces
  curpos = stream->curpos;

  new_step.first_name_offset = stream->names.n_used;
  rdsipath_name_t step_name = {0};
  if (stream->curpos >= stream->max_pos) {
    if (!root_end_ok) {
      // end of bytes without a full path step
      return RDSI_FORMAT_ERR;
    }
    step_name.type = RDSI_HERE;
    RDSI_RET_ON_ERR(add_name_to_table(stream, step_name));
    new_step.n_names = 1;
    return add_path_step(stream, new_step);
  }
  next2 = stream->stream + curpos;

  // consume match if present (could be //[@length = 5])
  if (next2[0] == '*') {
    step_name.type = RDSI_WILDCARD;
    step_name.len = 1;
    step_name.start = curpos;
    curpos += 1;
    stream->curpos = curpos;
  } else if (strncmp(next2, "..", 2) == 0 &&
             (curpos + 2 >= stream->max_pos || !is_name_char(next2[2]))) {
    step_name.type = RDSI_PARENT;
    curpos += 2;
    stream->curpos = curpos;
    // don't match .secretvar name to HERE
  } else if (strncmp(next2, ".", 1) == 0 &&
             (curpos + 1 >= stream->max_pos || !is_name_char(next2[1]))) {
    step_name.type = RDSI_HERE;
    curpos += 1;
    stream->curpos = curpos;
  } else if (next_stream_char(stream) == '[') {
    step_name.type = RDSI_NO_NAME;
  } else if (next2[0] == '(') {
    stream->curpos += 1;
    RDSI_RET_ON_ERR(eat_spaces(stream, false));
    bool closed = false;
    while (stream->curpos < stream->max_pos) {
      rdsipath_name_t alt_name = {0};
      offset alt_len = consume_name(stream, &alt_name);
      if (alt_len == UINT64_MAX || alt_name.num_ats == 2) return RDSI_FORMAT_ERR;
      RDSI_RET_ON_ERR(add_name_to_table(stream, alt_name));
      RDSI_RET_ON_ERR(eat_spaces(stream, false));
      char sep = next_stream_char(stream);
      if (sep == '|') {
        stream->curpos += 1;
        RDSI_RET_ON_ERR(eat_spaces(stream, false));
      } else if (sep == ')') {
        stream->curpos += 1;
        closed = true;
        break;
      } else {
        return RDSI_FORMAT_ERR;
      }
    }
    if (!closed) return RDSI_FORMAT_ERR;
  } else {
    // handles bare @, @", @@, @@", ending quote chars
    curpos = consume_name(stream, &step_name);
    // @@ names actually not allowed here (no /a/b/@@length)
    if (curpos == UINT64_MAX || step_name.num_ats == 2) return RDSI_FORMAT_ERR;
  }
  if (stream->names.n_used == (uint32_t)new_step.first_name_offset) {
    RDSI_RET_ON_ERR(add_name_to_table(stream, step_name));
  }
  new_step.n_names = stream->names.n_used - (uint32_t)new_step.first_name_offset;

  eat_spaces(stream, true); // always returns 0 when end_ok is true
  offset pred_pos = stream->preds.n_used;
  offset start_idx = pred_pos;
  // consume predicates if present
  next2 = stream->stream + stream->curpos;
  rdsipath_chain_type_t chain_op = NO_CHAIN;
  // handle chains of predicates [2][2]
  while (stream->curpos < stream->max_pos && next_stream_char(stream) == '[') {
    // first predicate for this step
    // increments stream->curpos past close of predicate (]|or|and)
    RDSI_RET_ON_ERR(consume_predicate(stream, &pred_pos, chain_op, &chain_op));
    eat_spaces(stream, false);
    // remaining predicates in this [] block
    while (chain_op != NO_CHAIN) {
      RDSI_RET_ON_ERR(consume_predicate(stream, &pred_pos, chain_op, &chain_op));
    }
  }
  (void) eat_spaces(stream, true);
  new_step.first_pred_offset = start_idx;
  new_step.n_predicates = pred_pos - start_idx;
  RDSI_RET_ON_ERR(add_path_step(stream, new_step));
  return RDSI_SUCCESS; //success

}

static rdsi_return_t eat_spaces(rdsipath_stream_t *stream, bool end_ok) {

  if (stream->curpos == stream->max_pos ||
      next_stream_char(stream) != ' ') {
    return RDSI_SUCCESS; // no spaces to eat;
  }

  while (next_stream_char(stream) == ' ') {
    stream->curpos++;
    if (stream->curpos >= stream->max_pos) {
      return end_ok ? RDSI_SUCCESS : RDSI_FORMAT_ERR; // got to EOB without finding a non-space
    }
  }
  return RDSI_SUCCESS;
}

// Currently we only support a subset of XPath's valid predicates,
// with one extension,  that are guaranteed to be resolvable with only the index:
//   [@@name op value] op comparison of metadata field against value
//   [value] for value int > 0  for positional predicates
//   [name] - existence of direct child <name> (quoted or not)
//   [@attrib] existence of R-level attribute <attrib>
//
// Predicates can be combined with `and` or `or`:
// [@@foo = 3 or @@bar <= 10]
// [foo and @@bar > 3]
// Most of the remaining predicate types require *values* of nodes
// which are not captured in the index. e.g. [./foo="bar"] requires
// the *value* of ./foo which is only in the actual serialization.
//
// NOTE: for deeply nested S4 class hierarchies, not all slots are
// going to be captured in the index, so some predicates that should
// be suppored based on their structure will not be resolvable in
// practice.
//
// updates stream->curpos, stream->pred_table, and *next_pred_idx
static rdsi_return_t consume_predicate(rdsipath_stream_t *stream, offset *next_pred_idx,
                         rdsipath_chain_type_t chain_op,
                         rdsipath_chain_type_t *next_chain_op) {
  offset pos_start = stream->curpos;
  offset pos_end, tmplen;
  rdsipath_name_t lhs_name;
  rdsipath_predicate_t pred_buff = {0};
  pred_buff.cmp_field = PRED_NONE;
  rdsipath_value_t rhs_val = {.start=UINT64_MAX, .len=UINT64_MAX, .type= NO_VALUE };
   if (chain_op == NO_CHAIN) {
    // consume starting [
    if (next_stream_char(stream) != '[')
      return RDSI_FORMAT_ERR;
    pos_end = pos_start + 1;
    stream->curpos = pos_end;
    RDSI_RET_ON_ERR(eat_spaces(stream, false));
  }
  // check for positional predicate
  // at least one digit and then closing bracket
  if (stream->curpos + 2 > stream->max_pos)
    return RDSI_FORMAT_ERR;
  if (isdigit((unsigned char) next_stream_char(stream))) {
    lhs_name.type = RDSI_NO_NAME;
    lhs_name.start = UINT64_MAX;
    lhs_name.len = UINT64_MAX;
    pred_buff.lhs = lhs_name;
    pred_buff.op = PATHPOS;
    // advances stream->curpos on success
    // calls eat_spaces and check_predicate_end internally
    RDSI_RET_ON_ERR(consume_value(stream, &rhs_val, next_chain_op));
    pred_buff.rhs = rhs_val;
    pred_buff.chain_op = chain_op; //we want incoming chain op here not one we detect at end
    RDSI_RET_ON_ERR(add_predicate_to_table(stream, pred_buff, *next_pred_idx));
    *next_pred_idx += 1;
    return RDSI_SUCCESS;
  } else { // existence and comparison predicate cases
    // name (possibly @-ed) <spaces> op <spaces> value (possibly quoted)
  
    tmplen = consume_name(stream, &lhs_name);
    if (tmplen == UINT64_MAX)
      return RDSI_FORMAT_ERR;
    pred_buff.lhs = lhs_name;
    if (check_predicate_end(stream, next_chain_op) == RDSI_SUCCESS) {
      if (lhs_name.num_ats == 2) return RDSI_FORMAT_ERR; // [@@field] is not allowed 
      // we have a name by itself -> existence check;
      pred_buff.op = PATHEXIST;
      pred_buff.rhs = rhs_val; // NO_VALUE
      pred_buff.chain_op = chain_op; // old value
      RDSI_RET_ON_ERR(add_predicate_to_table(stream, pred_buff, *next_pred_idx));
      *next_pred_idx += 1;
      return RDSI_SUCCESS;
    }

    // from here we are in a *comparison predicate*.
    // only fields  (@@) or attributes whose values we intern
    // in the index are allowed on the lhs here
    // this catches the non-@ comparison and the disallowed @ comparison error cases. 
    if (lhs_name.num_ats == 2) {
      pred_buff.cmp_field = str_to_pred_cmp(stream->stream + lhs_name.start, lhs_name.len);
      if (pred_buff.cmp_field == PRED_NOT_COMPARABLE) return RDSI_FORMAT_ERR;
    } else if (lhs_name.num_ats == 1) {
      // currently we don't intern any so none are allowed
      // but this is where the check will go when we do...    
      return RDSI_FORMAT_ERR;
    } else {
      return RDSI_FORMAT_ERR;
    }
    RDSI_RET_ON_ERR(consume_predicate_op(stream, &pred_buff));

    RDSI_RET_ON_ERR(consume_value(stream, &rhs_val, next_chain_op));
    pred_buff.rhs = rhs_val;
    pred_buff.chain_op = chain_op;
    RDSI_RET_ON_ERR(add_predicate_to_table(stream, pred_buff, *next_pred_idx));
    *next_pred_idx += 1;
    eat_spaces(stream, true);
  
    return RDSI_SUCCESS;
  }
}

static rdsi_return_t consume_predicate_op(rdsipath_stream_t *stream, rdsipath_predicate_t *pred_buff) {
  
    // spaces eaten by check_predicate_end between name and op
    // not an exitence check so we need op value close (] or chain op).
    // at least 1 for op, one for value, one for ]
    if (stream->curpos + 3 > stream->max_pos) return RDSI_FORMAT_ERR;

    if (strncmp(stream->stream + stream->curpos, ">=", 2) == 0) {
      pred_buff->op = PATHGEQTHAN;
      stream->curpos += 2;
    } else if (strncmp(stream->stream + stream->curpos, ">", 1) == 0) {
      pred_buff->op = PATHGRTHAN;
      stream->curpos += 1;
    } else if (strncmp(stream->stream + stream->curpos, "<=", 2) == 0) {
      pred_buff->op = PATHLEQTHAN;
      stream->curpos += 2;
    } else if (strncmp(stream->stream + stream->curpos, "<", 1) == 0) {
      pred_buff->op = PATHLTHAN;
      stream->curpos += 1;
    } else if (strncmp(stream->stream + stream->curpos, "!=", 2) == 0) {
      pred_buff->op = PATHNEQUAL;
      stream->curpos += 2;
      // as a kindness for R users
    } else if (strncmp(stream->stream + stream->curpos, "==", 2) == 0) {
      pred_buff->op = PATHEQUAL;
      stream->curpos += 2;
    } else if (strncmp(stream->stream + stream->curpos, "=", 1) == 0) {
      pred_buff->op = PATHEQUAL;
      stream->curpos += 1;
    } else {
      return RDSI_FORMAT_ERR;
    }
    return RDSI_SUCCESS;
}

static rdsi_return_t add_predicate_to_table(rdsipath_stream_t *stream, rdsipath_predicate_t newpred,
                            offset pred_idx) {
  (void)pred_idx;
  rdsi_return_t failure;
  RDSI_TABLE_PUSH(stream->pred_table, stream->preds, newpred, 256, failure);
  return failure;
}

static rdsi_return_t check_predicate_end(rdsipath_stream_t *stream, rdsipath_chain_type_t *next_chain_op) {
  rdsi_return_t ret = RDSI_FORMAT_ERR;
  RDSI_RET_ON_ERR(eat_spaces(stream, false));
  if (stream->curpos < stream->max_pos && 
      next_stream_char(stream) == ']') {
    stream->curpos += 1;
    *next_chain_op = NO_CHAIN;
    return RDSI_SUCCESS;
  }
  // chain cases
  if (stream->curpos < stream->max_pos - 1 &&
      strncmp(stream->stream + stream->curpos, "or", 2) == 0) {
    stream->curpos += 2;
    *next_chain_op = PATHOR;
    ret = eat_spaces(stream, false);
  } else if (stream->curpos < stream->max_pos - 2 &&
      strncmp(stream->stream + stream->curpos, "and", 3) == 0) {
        stream->curpos += 3;
        *next_chain_op = PATHAND;
        ret = eat_spaces(stream, false);
  } // else ret remains zero, bad predicate end
  return ret;
}

static rdsi_return_t consume_value(rdsipath_stream_t *stream, rdsipath_value_t *val, rdsipath_chain_type_t *next_chain_op) {
  RDSI_RET_ON_ERR(eat_spaces(stream, false));
  offset pos_start = stream->curpos;
  char firstchar = next_stream_char(stream);
  bool found = false;
  if (is_quote_char(firstchar)) {
    stream->curpos += 1; //opening quote
    pos_start = stream->curpos; // updated to skip opening quote
    // need closing quote char and predicate end (at least ])
    for (; stream->curpos < stream->max_pos; stream->curpos++) {
      if (stream->stream[stream->curpos] == firstchar) {
        found = true;
        break;
      }
    }
    if (!found)
      return RDSI_FORMAT_ERR;            // quote never closed;

    val->start = pos_start;
    val->len = stream->curpos - pos_start;
    val->type = STRINGVAL;
    stream->curpos += 1; // closing quote
  } else {
    char *end;
    int64_t numval = strtoll(stream->stream + pos_start, &end, 10);
    if (!end || end == stream->stream + pos_start)
      return RDSI_FORMAT_ERR;
    val->start = pos_start;
    val->len = end - (stream->stream + pos_start);
    val->type = NUMVAL;
    val->num_val = numval;
    stream->curpos = pos_start + val->len;
  }
  // eats spaces and ensures predicate end follows but doesn't
  // consume it.
  eat_spaces(stream, false);

  return check_predicate_end(stream, next_chain_op);
}

rdsipath_value_type_t pred_cmp_to_valtype(rdsi_pred_cmp_t cmp) {
  rdsipath_value_type_t ret = NO_VALUE;
  if (cmp >= 140) {
    ret = STRINGVAL;
  } else if (cmp >= 120) {
    ret = BOOLVAL;
  } else if (cmp >= 100) {
    ret = NUMVAL;
  }
  return ret;
}

typedef struct {
  const char *name;
  uint32_t name_bytes;
  rdsi_pred_cmp_t id;
} rdsi_pred_comparable_t;

// these are the only things that can be used in comparison predicates
// because we track them in the index. Existence checking with @name is always
// fine.
// TODO add dim, etc. once the indexer captures their *values*
// rather than just their presence, as it does for all attributes
#define RDSI_MAKE_COMPARABLE_PRED(str, id) {(str), sizeof(str) - 1, (id)}
static const rdsi_pred_comparable_t COMPARABLE_PRED_NAMES[] = {
    RDSI_MAKE_COMPARABLE_PRED("length", PRED_LENGTH),
    RDSI_MAKE_COMPARABLE_PRED("type", PRED_TYPE),
    RDSI_MAKE_COMPARABLE_PRED("class", PRED_CLASS),
    RDSI_MAKE_COMPARABLE_PRED("n_kids", PRED_N_KIDS),
    RDSI_MAKE_COMPARABLE_PRED("n_attrib", PRED_N_ATTRIB),
    RDSI_MAKE_COMPARABLE_PRED("nbytes", PRED_NBYTES),
    RDSI_MAKE_COMPARABLE_PRED("is_obj", PRED_IS_OBJ),
    RDSI_MAKE_COMPARABLE_PRED("is_s4", PRED_IS_S4)
};

rdsi_pred_cmp_t str_to_pred_cmp(const char *str, size_t len) {
  size_t n = sizeof(COMPARABLE_PRED_NAMES) / sizeof(COMPARABLE_PRED_NAMES[0]);
  for (size_t i = 0; i < n; i++) {
    if (COMPARABLE_PRED_NAMES[i].name_bytes == len &&
        strncmp(str, COMPARABLE_PRED_NAMES[i].name, len) == 0)
      return COMPARABLE_PRED_NAMES[i].id;
  }
  return PRED_NOT_COMPARABLE;
}
