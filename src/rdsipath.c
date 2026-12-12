#include "indexrds.h"
#include <string.h>


// 0 for success including noop, -1 for reaching EOB without nonspaces iff !end_ok
// always returns 0 if end_ok
int eat_spaces(rdsipath_stream_t *stream, bool end_ok);

// 0 for found predicate end (] or chain op, discounting spaces)
// -1 for no predicate end found before EOF or non-space non-predicate-ending char
int check_predicate_end(rdsipath_stream_t *stream, rdsipath_chain_type_t *next_chain_op);

int consume_value(rdsipath_stream_t *stream, rdsipath_value_t *val, rdsipath_chain_type_t *next_chain_op);
// 0 for successful add, -1 for failure
// will grow stream->pred_table as needed
int add_predicate_to_table(rdsipath_stream_t *stream, rdsipath_predicate_t newpred, 
                            offset pred_idx);

int grow_pred_table(rdsipath_stream_t *stream, offset new_pred_idx);

int consume_predicate(rdsipath_stream_t *stream, offset *next_pred_idx,
                      rdsipath_chain_type_t chain_op,
                      rdsipath_chain_type_t *next_chain_op);

int parse_path_step(rdsipath_stream_t *stream, offset next_idx,
                    offset parent_idx);

// names can have . or _ in them in R
static inline bool is_name_char(char c, bool inquote) {
  return isalnum((unsigned char)c) || c == '_' || c == '.' ||
         (inquote && c == ' ');
}

static inline char next_stream_char(rdsipath_stream_t *stream) { return stream->stream[stream->curpos]; }

// names can be surrouned by " or ' and then can have spaces in them
static inline bool is_quote_char(char c) { return c == '\'' || c == '"'; }

void rdsipath_free_stream(rdsipath_stream_t *stream);
rdsipath_stream_t *rdsipath_stream_init(const char* path_str) {
  size_t path_len = strlen(path_str);
  bool bad = false;
  int failed;
  if (path_len == 0) return NULL;
  rdsipath_stream_t *stream = (rdsipath_stream_t*)calloc(1, sizeof(rdsipath_stream_t));
  if (!stream) return NULL;
  stream->stream = calloc(path_len + 1, sizeof(char));
  if (!stream->stream) {free(stream); return NULL;}
  stream->stream = memcpy(stream->stream, path_str, path_len);
  stream->stream[path_len] = '\0'; // ensure we still have the null terminator
  stream->curpos = 0;
  stream->max_pos = path_len;
  stream->nsteps = 0;
  stream->step_table = calloc(1, sizeof(rdsipath_step_t));
  if (!stream->step_table) bad = true;
  else stream->max_steps = 1;
  stream->pred_table = calloc(1, sizeof(rdsipath_predicate_t));
  if (!stream->pred_table) bad = true;
  else stream->max_npred = 1;
  stream->npreds = 0;
  if (bad) { rdsipath_free_stream(stream); return NULL;}
  return stream;
}

int rdsipath_parse(rdsipath_stream_t *stream) {
  int failed;
  
  offset parent_idx = UINT64_MAX; // the index of the parent step, UINT64_MAX = no parent
  offset cur_idx = 0;
  while (stream->curpos < stream->max_pos) {
    failed = parse_path_step(stream, cur_idx, parent_idx);
    if (failed) return failed;
    parent_idx = cur_idx;
    cur_idx += 1;
  }
  (void) eat_spaces(stream, true);
  return failed;
}

// safe even for corrupt partially initialized streams
void rdsipath_free_stream(rdsipath_stream_t *stream) {
  if (!stream) return;
  if (stream->stream) free(stream->stream);
  if (stream->step_table) free(stream->step_table);
  if (stream->pred_table) free(stream->pred_table);
  free(stream);
}
// return number of characters consumed, stream->curpos is updated in place
// out is populated in place
offset consume_name(rdsipath_stream_t *stream,
                    rdsipath_name_t *out, bool in_quote) {
  offset startpos;
  char qchar = 0; // -Wmaybe-uninitialized
  if (stream->curpos >= stream->max_pos) return UINT64_MAX; // bad starting pos
  if (is_quote_char(next_stream_char(stream))) {
    in_quote = true;
    qchar = next_stream_char(stream);
    stream->curpos += 1;
  }
  startpos = stream->curpos;
  while (stream->curpos < stream->max_pos &&
         is_name_char(next_stream_char(stream), in_quote)) {
    stream->curpos += 1;
  }
  out->start = startpos; // after opening quote
  out->len = stream->curpos - startpos;  // length without quotes

  if (in_quote && (stream->curpos == stream->max_pos || stream->stream[stream->curpos] != qchar)) {
    return UINT64_MAX;
  } else if (!in_quote && stream->curpos == startpos) { // we didn't find any name (including "")
    return UINT64_MAX;
  } else {
    stream->curpos += (offset)in_quote;
  }
   return (offset)(out->len);
}

int add_path_step(rdsipath_stream_t *stream, rdsipath_step_t new_step) {
  if (stream->nsteps >= stream->max_steps) {
    uint32_t new_max = (stream->max_steps == 0) ? 2 : stream->max_steps * 2;
    rdsipath_step_t *new_step_table = (rdsipath_step_t*)realloc(stream->step_table, new_max * sizeof(rdsipath_step_t));
    if (!new_step_table) return -1;
    stream->step_table = new_step_table;
    stream->max_steps = new_max;
  }
  stream->step_table[stream->nsteps] = new_step;
  stream->nsteps += 1;
  return 0;
}

int parse_path_step(rdsipath_stream_t *stream, offset next_idx,
                    offset parent_idx) {
  offset curpos = stream->curpos;
  const char *next2 = stream->stream + curpos;
  int failed;

  bool done = false;
  rdsipath_step_t new_step = {0};

  // consume axis
  if (strncmp(next2, "//", 2) == 0) {
    new_step.axis = DESCENDENT;
    curpos += 2;
  } else if (strncmp(next2, "/", 1) == 0) {
    new_step.axis = CHILD;
    curpos += 1;
  } else {
    return -1; // no axis
  }
  new_step.parent_idx = parent_idx;
  stream->curpos = curpos;
  // eat spaces
  if (eat_spaces(stream, false) != 0) {
    return -1;
  }

  // might be updated by eat_spaces
  curpos = stream->curpos;

  if (stream->curpos >= stream->max_pos) {
    // end of bytes without a full path step
    return -1;
  } else {
    next2 = stream->stream + curpos;
  }

  // consume match if present (could be //[@length = 5])
  if (next2[0] == '*') {
    new_step.name.type = WILDCARD;
    new_step.name.len = 1;
    new_step.name.start = curpos;
    curpos += 1;
    stream->curpos = curpos;
  } else if (strncmp(next2, "..", 2) == 0 &&
             (curpos + 2 >= stream->max_pos || !is_name_char(next2[2], false))) {
    new_step.name.type = PARENT;
    curpos += 2;
    stream->curpos = curpos;
    // don't match .secretvar name to HERE
  } else if (strncmp(next2, ".", 1) == 0 &&
             (curpos + 1 >= stream->max_pos || !is_name_char(next2[1], false))) {
    new_step.name.type = HERE;
    curpos += 1;
    stream->curpos = curpos;
  } else if (is_name_char(next2[0], false)) {
    new_step.name.type = NAME_BARE;
    // consume name updates stream->curpos
    offset newpos = consume_name(stream, &new_step.name, false);
    if (newpos == UINT64_MAX)
      return -1;
    // TODO combine these because this separation is dumb!
  } else if (is_quote_char(next2[0])) {
    new_step.name.type = NAME_QUOTED;
    offset newpos = consume_name(stream, &new_step.name, true);
    if (newpos == UINT64_MAX)
      return -1;
  } else if (next2[0] == '@') {
    new_step.name.type = is_quote_char(next2[1]) ? NAME_ATED_QUOTED : NAME_ATED;
    stream->curpos += 1;
    offset newpos = consume_name(stream, &new_step.name,
                                 new_step.name.type == NAME_ATED_QUOTED);
    if (newpos == UINT64_MAX)
      return -1;
  } else if (next_stream_char(stream) == '[') {
    new_step.name.type = NO_NAME;
  } else {
    // bad next char
    return -1;
  }

  eat_spaces(stream, true); // always returns 0 when end_ok is true
  offset pred_pos = stream->npreds;
  offset start_idx = pred_pos;
  // consume predicates if present
  next2 = stream->stream + stream->curpos;
  rdsipath_chain_type_t chain_op = NO_CHAIN;
  // handle chains of predicates [2][2]
  while (stream->curpos < stream->max_pos && next_stream_char(stream) == '[') {
    // first predicate for this step
    // increments stream->curpos past close of predicate (]|or|and)
    failed = consume_predicate(stream, &pred_pos, chain_op, &chain_op);
    if (failed) return -1;
    eat_spaces(stream, false);
    // remaining predicates in this [] block
    while (chain_op != NO_CHAIN) {
      failed = consume_predicate(stream, &pred_pos, chain_op, &chain_op);
      if (failed) return -1;
    }
  }
  (void) eat_spaces(stream, true);
  new_step.first_pred_offset = start_idx;
  new_step.n_predicates = pred_pos - start_idx;
  failed = add_path_step(stream, new_step);
  if (failed) return -1;
  return 0; //success

}

int eat_spaces(rdsipath_stream_t *stream, bool end_ok) {

  if (stream->curpos == stream->max_pos ||
      next_stream_char(stream) != ' ') {
    return 0; // no spaces to eat;
  }

  while (next_stream_char(stream) == ' ') {
    stream->curpos++;
    if (stream->curpos >= stream->max_pos) {
      return end_ok ? 0 : -1; // got to EOB without finding a non-space
    }
  }
  return 0;
}

// Currently we only support a subset of XPath's valid predicates,
// that are guaranteed to be resolvable with only the index:
//   [@name op value] op comparison of metadata field against value
//   [value] for value int > 0  for positional predicates
//   [name] - existence of direct child <name> (quoted or not)
//   [@name] existence of metadata field <name>
//
// Predicates can be combined with `and` or `or`:
// [@foo = 3 or @bar <= 10]
// [foo and @bar > 3]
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
int consume_predicate(rdsipath_stream_t *stream, offset *next_pred_idx,
                         rdsipath_chain_type_t chain_op,
                         rdsipath_chain_type_t *next_chain_op) {
  offset pos_start = stream->curpos;
  offset pos_end, tmplen;
  char *end; // used in strtoll calls
  rdsipath_name_t lhs_name;
  rdsipath_predicate_t pred_buff = {0};
  rdsipath_value_t rhs_val = {.start=UINT64_MAX, .len=UINT64_MAX, .type= NO_VALUE };
  int failed;
  if (chain_op == NO_CHAIN) {
    // consume starting [
    if (next_stream_char(stream) != '[')
      return -1;
    pos_end = pos_start + 1;
    stream->curpos = pos_end;
    failed = eat_spaces(stream, false);
    if (failed) return -1;
  }
  int64_t ncharread;
  // check for positional predicate
  // at least one digit and then closing bracket
  if (stream->curpos >= stream->max_pos - 2)
    return -1;
  if (isdigit(next_stream_char(stream))) {
    lhs_name.type = NO_NAME;
    lhs_name.start = UINT64_MAX;
    lhs_name.len = UINT64_MAX;
    pred_buff.lhs = lhs_name;
    pred_buff.op = PATHPOS;
    // advances stream->curpos on success
    // calls eat_spaces and check_predicate_end internally
    failed = consume_value(stream, &rhs_val, next_chain_op);
    if (failed) return -1;
    pred_buff.rhs = rhs_val;
    pred_buff.chain_op = chain_op; //we want incoming chain op here not one we detect at end
    failed = add_predicate_to_table(stream, pred_buff, *next_pred_idx);
    if (failed) return -1;
    *next_pred_idx += 1;
    return 0;
  } else { // existence and comparison predicate cases
    // name (possibly @-ed) <spaces> op <spaces> value (possibly quoted)
    bool ated = false;
    if (next_stream_char(stream) == '@') {
      ated = true;
      stream->curpos += 1;
    }
    // this will be incremented below if its ated
    lhs_name.type = is_quote_char(next_stream_char(stream)) ? NAME_QUOTED : NAME_BARE;

    tmplen = consume_name(stream, &lhs_name, is_quote_char(next_stream_char(stream)));
    if (tmplen == UINT64_MAX)
      return -1;
    if (ated) {
      lhs_name.type = lhs_name.type + 1; // BARE->ATED, QUOTED->ATED_QUOTED
    }
    lhs_name.len = tmplen;
    pred_buff.lhs = lhs_name;
    if (check_predicate_end(stream, next_chain_op) == 0) {
      // we have a name by itself -> existence check;
      pred_buff.op = ated ? PATHATEXIST : PATHNMEXIST;
      pred_buff.rhs = rhs_val; // NO_VALUE
      pred_buff.chain_op = chain_op; // old value
      failed = add_predicate_to_table(stream, pred_buff, *next_pred_idx);
      if (failed) return -1;
      *next_pred_idx += 1;
      return 0;
    }

    // spaces eaten by check_predicate_end between name and op
    // not an exitence check so we need op value close (] or chain op).
    // at least 1 for op, one for value, one for ]
    if (stream->curpos >= stream->max_pos - 3) return -1;

    if (strncmp(stream->stream + stream->curpos, ">=", 2) == 0) {
      pred_buff.op = PATHGEQTHAN;
      stream->curpos += 2;
    } else if (strncmp(stream->stream + stream->curpos, ">", 1) == 0) {
      pred_buff.op = PATHGRTHAN;
      stream->curpos += 1;
    } else if (strncmp(stream->stream + stream->curpos, "<=", 2) == 0) {
      pred_buff.op = PATHLEQTHAN;
      stream->curpos += 2;
    } else if (strncmp(stream->stream + stream->curpos, "<", 1) == 0) {
      pred_buff.op = PATHLTHAN;
      stream->curpos += 1;
    } else if (strncmp(stream->stream + stream->curpos, "!=", 2) == 0) {
      pred_buff.op = PATHNEQUAL;
      stream->curpos += 2;
      // as a kindness for R users
    } else if (strncmp(stream->stream + stream->curpos, "==", 2) == 0) {
      pred_buff.op = PATHEQUAL;
      stream->curpos += 2;
    } else if (strncmp(stream->stream + stream->curpos, "=", 1) == 0) {
      pred_buff.op = PATHEQUAL;
      stream->curpos += 1;
    } else {
      return -1;
    }

    failed = consume_value(stream, &rhs_val, next_chain_op);
    if (failed) return -1;
    pred_buff.rhs = rhs_val;
    pred_buff.chain_op = chain_op;
    failed = add_predicate_to_table(stream, pred_buff, *next_pred_idx);
    if (failed) return -1;
    *next_pred_idx += 1;
    eat_spaces(stream, true);
  
    return 0;
  }
}

int add_predicate_to_table(rdsipath_stream_t *stream, rdsipath_predicate_t newpred, 
                            offset pred_idx) {
  int failed;
  if (pred_idx >= stream->max_npred) {
    failed = grow_pred_table(stream, pred_idx);
    if (failed) return -1;
  }
  stream->pred_table[pred_idx] = newpred;
  stream->npreds += 1;
  return 0;
}

int grow_pred_table(rdsipath_stream_t *stream, offset new_pred_idx) {
  if (new_pred_idx < stream->max_npred)  return 0;
  offset newsize = (stream->max_npred == 0) ? 4 : stream->max_npred * 2;
  rdsipath_predicate_t *safety;
  while (new_pred_idx >= stream->max_npred) {
    safety = realloc(stream->pred_table,
                                 newsize * sizeof(rdsipath_predicate_t));
    if (safety == NULL)  return -1;
    stream->pred_table = safety;
    stream->max_npred = newsize;
    newsize *= 2;
  }
  return 0;
}

int check_predicate_end(rdsipath_stream_t *stream, rdsipath_chain_type_t *next_chain_op) {
  int ret = -1;
  int fail = eat_spaces(stream, false);
  if (fail) return -1;
  if (stream->curpos < stream->max_pos && 
      next_stream_char(stream) == ']') {
    stream->curpos += 1;
    *next_chain_op = NO_CHAIN;
    return 0;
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

int consume_value(rdsipath_stream_t *stream, rdsipath_value_t *val, rdsipath_chain_type_t *next_chain_op) {
  int failed = eat_spaces(stream, false);
  if (failed) return -1;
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
      return -1;            // quote never closed;

    val->start = pos_start;
    val->len = stream->curpos - pos_start;
    val->type = STRING;
    stream->curpos += 1; // closing quote
  } else {
    char *end;
    int64_t numval = strtoll(stream->stream + pos_start, &end, 10);
    if (!end || end == stream->stream + pos_start)
      return -1;
    val->start = pos_start;
    val->len = end - (stream->stream + pos_start);
    val->type = NUMVALUE;
    val->num_val = numval;
    stream->curpos = pos_start + val->len;
  }
  // eats spaces and ensures predicate end follows but doesn't
  // consume it.
  eat_spaces(stream, false);

  return check_predicate_end(stream, next_chain_op);
}
