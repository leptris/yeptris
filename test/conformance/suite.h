/* suite.h — yaml-test-suite src/ frontmatter loader (TODO.impl/16).
 *
 * Independent of the library under test: a tiny hand parser for the
 * suite's src/<id>.yaml shape (one sequence item mapping with `|`
 * block fields), so a parser bug cannot corrupt the harness itself.
 */
#ifndef YTS_SUITE_H
#define YTS_SUITE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char id[8];
    char* yaml;  /* input (never NULL) */
    char* tree;  /* expected event tree */
    char* fail;  /* "true" when the input must fail to parse */
    char* error; /* legacy expected-error marker */
    char* json;  /* expected JSON value (suite's json field, inherited
                  * from the previous entry when absent — the suite's
                  * own data-branch cache rule, #2019) */
} yts_case;

/* Loads every src/<id>.yaml case; returns count, *out malloc'd array
 * (free with yts_free). Returns -1 on I/O failure. */
long yts_load(const char* src_dir, yts_case** out);
void yts_free(yts_case* cases, long n);

/* The ready-to-parse input for a case: block-field content joined with
 * exactly one trailing newline, visualization glyphs decoded. Caller
 * frees. (Shared with the libyaml differential, TODO.impl/17.) */
char* yts_case_input(const yts_case* c);

#ifdef __cplusplus
}
#endif

#endif /* YTS_SUITE_H */
