/*
** 2026-11-01
**
** Test program for SQLite native Apache Arrow export APIs.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "sqlite3.h"
#include "sqlite_arrow.h"

#define TEST_ASSERT(cond, msg) do { \
  if (!(cond)) { \
    fprintf(stderr, "ASSERTION FAILED: %s (at %s:%d)\n", msg, __FILE__, __LINE__); \
    exit(1); \
  } \
} while(0)

static void test_schema_inference(sqlite3 *db){
  printf("Running test_schema_inference...\n");
  sqlite3_stmt *pStmt = NULL;
  int rc = sqlite3_prepare_v2(db, 
    "SELECT 100 AS id, 'hello' AS msg, 3.14 AS val, x'010203' AS bin, NULL AS empty", 
    -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare failed");

  struct ArrowSchema schema;
  rc = sqlite3_arrow_schema_from_stmt(pStmt, 0, &schema);
  TEST_ASSERT(rc == SQLITE_OK, "schema extraction failed");
  TEST_ASSERT(strcmp(schema.format, "+s") == 0, "root schema must be +s");
  TEST_ASSERT(schema.n_children == 5, "root schema must have 5 children");

  /* Column 0: id -> "l" (inferred via speculative step) */
  TEST_ASSERT(strcmp(schema.children[0]->name, "id") == 0, "col 0 name");
  TEST_ASSERT(strcmp(schema.children[0]->format, "l") == 0, "col 0 format should be 'l'");

  /* Column 1: msg -> "u" */
  TEST_ASSERT(strcmp(schema.children[1]->name, "msg") == 0, "col 1 name");
  TEST_ASSERT(strcmp(schema.children[1]->format, "u") == 0, "col 1 format should be 'u'");

  /* Column 2: val -> "g" */
  TEST_ASSERT(strcmp(schema.children[2]->name, "val") == 0, "col 2 name");
  TEST_ASSERT(strcmp(schema.children[2]->format, "g") == 0, "col 2 format should be 'g'");

  /* Column 3: bin -> "z" */
  TEST_ASSERT(strcmp(schema.children[3]->name, "bin") == 0, "col 3 name");
  TEST_ASSERT(strcmp(schema.children[3]->format, "z") == 0, "col 3 format should be 'z'");

  sqlite3_arrow_schema_release(&schema);

  /* Statement must be in reset state after schema extraction */
  TEST_ASSERT(sqlite3_stmt_busy(pStmt) == 0, "statement must not be busy after schema extraction");

  sqlite3_finalize(pStmt);
  printf("test_schema_inference PASSED\n");
}

static void test_batch_and_stream(sqlite3 *db){
  printf("Running test_batch_and_stream with bit-packed BOOLEAN...\n");
  char *zErrMsg = NULL;
  int rc = sqlite3_exec(db, 
    "CREATE TABLE test_data ("
    "  id INTEGER PRIMARY KEY,"
    "  name TEXT,"
    "  score REAL,"
    "  is_active BOOL,"
    "  notes TEXT"
    ");", NULL, NULL, &zErrMsg);
  TEST_ASSERT(rc == SQLITE_OK, zErrMsg ? zErrMsg : "create table failed");

  /* Insert 10 rows: some with NULLs and alternating booleans */
  rc = sqlite3_exec(db,
    "INSERT INTO test_data VALUES (1, 'Alice', 95.5, 1, 'Top student');"
    "INSERT INTO test_data VALUES (2, 'Bob', 80.0, 0, NULL);"
    "INSERT INTO test_data VALUES (3, NULL, 72.5, 1, 'Needs improvement');"
    "INSERT INTO test_data VALUES (4, 'David', NULL, 0, 'Absent');"
    "INSERT INTO test_data VALUES (5, 'Eve', 88.0, 1, 'Good');"
    "INSERT INTO test_data VALUES (6, 'Frank', 60.5, 0, 'Pass');"
    "INSERT INTO test_data VALUES (7, 'Grace', 99.0, 1, 'Excellence');"
    "INSERT INTO test_data VALUES (8, 'Heidi', 85.0, 0, 'Active');"
    "INSERT INTO test_data VALUES (9, 'Ivan', 91.5, 1, 'Great');"
    "INSERT INTO test_data VALUES (10, 'Judy', 79.0, 0, 'Fair');",
    NULL, NULL, &zErrMsg);
  TEST_ASSERT(rc == SQLITE_OK, zErrMsg ? zErrMsg : "insert failed");

  sqlite3_stmt *pStmt = NULL;
  rc = sqlite3_prepare_v2(db, "SELECT id, name, score, is_active, notes FROM test_data ORDER BY id", -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare failed");

  /* Test stream with batch_size = 4 (expect batches of sizes: 4, 4, 2, then end) */
  struct ArrowArrayStream stream;
  rc = sqlite3_arrow_export(pStmt, 4, 0, &stream);
  TEST_ASSERT(rc == SQLITE_OK, "arrow_export failed");

  struct ArrowSchema streamSchema;
  rc = stream.get_schema(&stream, &streamSchema);
  TEST_ASSERT(rc == 0, "get_schema failed");
  TEST_ASSERT(streamSchema.n_children == 5, "5 cols expected");
  TEST_ASSERT(strcmp(streamSchema.children[3]->format, "b") == 0, "col 3 must be 'b' for BOOL");
  sqlite3_arrow_schema_release(&streamSchema);

  int batch_count = 0;
  int64_t total_rows = 0;

  while(1){
    struct ArrowArray batch;
    rc = stream.get_next(&stream, &batch);
    TEST_ASSERT(rc == 0, "get_next failed");
    if( batch.release == NULL || batch.length == 0 ){
      /* Stream exhausted */
      break;
    }
    batch_count++;
    total_rows += batch.length;

    if( batch_count == 1 ){
      TEST_ASSERT(batch.length == 4, "batch 1 length should be 4");
      /* Check id column (int64) */
      struct ArrowArray *colId = batch.children[0];
      const int64_t *idVals = (const int64_t*)colId->buffers[1];
      TEST_ASSERT(idVals[0] == 1, "row 1 id");
      TEST_ASSERT(idVals[1] == 2, "row 2 id");
      TEST_ASSERT(idVals[2] == 3, "row 3 id");
      TEST_ASSERT(idVals[3] == 4, "row 4 id");

      /* Check name column (text, with NULL at row index 2) */
      struct ArrowArray *colName = batch.children[1];
      const uint8_t *nameBitmap = (const uint8_t*)colName->buffers[0];
      const int32_t *nameOffsets = (const int32_t*)colName->buffers[1];
      const char *nameData = (const char*)colName->buffers[2];

      /* Row 0: Alice */
      TEST_ASSERT((nameBitmap[0] & (1 << 0)) != 0, "row 0 name not null");
      int len0 = nameOffsets[1] - nameOffsets[0];
      TEST_ASSERT(len0 == 5 && strncmp(nameData + nameOffsets[0], "Alice", 5) == 0, "Alice");

      /* Row 2: NULL */
      TEST_ASSERT((nameBitmap[0] & (1 << 2)) == 0, "row 2 name is null");
      TEST_ASSERT(colName->null_count >= 1, "null count at least 1");

      /* Check score column (float64, row 3 is NULL) */
      struct ArrowArray *colScore = batch.children[2];
      const uint8_t *scoreBitmap = (const uint8_t*)colScore->buffers[0];
      const double *scoreVals = (const double*)colScore->buffers[1];
      TEST_ASSERT((scoreBitmap[0] & (1 << 0)) != 0, "row 0 score valid");
      TEST_ASSERT(scoreVals[0] == 95.5, "row 0 score val");
      TEST_ASSERT((scoreBitmap[0] & (1 << 3)) == 0, "row 3 score null");

      /* Check is_active column (bit-packed boolean: row 0=1, 1=0, 2=1, 3=0) */
      struct ArrowArray *colBool = batch.children[3];
      const uint8_t *boolDataBitmap = (const uint8_t*)colBool->buffers[1];
      TEST_ASSERT((boolDataBitmap[0] & (1 << 0)) != 0, "row 0 bool == 1");
      TEST_ASSERT((boolDataBitmap[0] & (1 << 1)) == 0, "row 1 bool == 0");
      TEST_ASSERT((boolDataBitmap[0] & (1 << 2)) != 0, "row 2 bool == 1");
      TEST_ASSERT((boolDataBitmap[0] & (1 << 3)) == 0, "row 3 bool == 0");
    } else if( batch_count == 2 ){
      TEST_ASSERT(batch.length == 4, "batch 2 length should be 4");
    } else if( batch_count == 3 ){
      TEST_ASSERT(batch.length == 2, "batch 3 length should be 2");
      struct ArrowArray *colId = batch.children[0];
      const int64_t *idVals = (const int64_t*)colId->buffers[1];
      TEST_ASSERT(idVals[0] == 9, "row 9 id");
      TEST_ASSERT(idVals[1] == 10, "row 10 id");
    }

    /* Release batch */
    sqlite3_arrow_array_release(&batch);
  }

  TEST_ASSERT(batch_count == 3, "expected 3 batches");
  TEST_ASSERT(total_rows == 10, "expected 10 total rows");

  /* Release stream and statement */
  sqlite3_arrow_stream_release(&stream);
  sqlite3_finalize(pStmt);
  printf("test_batch_and_stream PASSED\n");
}

static void test_flags_behavior(sqlite3 *db){
  printf("Running test_flags_behavior...\n");
  char *zErrMsg = NULL;
  int rc = sqlite3_exec(db, 
    "CREATE TABLE t_mixed(id INT, val INT);"
    "INSERT INTO t_mixed VALUES(1, 'not_an_int');", 
    NULL, NULL, &zErrMsg);
  TEST_ASSERT(rc == SQLITE_OK, "setup t_mixed");

  sqlite3_stmt *pStmt = NULL;
  rc = sqlite3_prepare_v2(db, "SELECT id, val FROM t_mixed", -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare t_mixed");

  /* 1. With SQLITE_ARROW_STRICT_TYPES, expect SQLITE_MISMATCH */
  struct ArrowArray batch;
  rc = sqlite3_step_arrow_batch(pStmt, 10, SQLITE_ARROW_STRICT_TYPES, &batch, NULL);
  TEST_ASSERT(rc == SQLITE_MISMATCH, "must fail with MISMATCH on invalid type under strict mode");
  sqlite3_finalize(pStmt);

  /* 2. With SQLITE_ARROW_STRING_FALLBACK, expect format "u" */
  rc = sqlite3_prepare_v2(db, "SELECT id, val FROM t_mixed", -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare t_mixed 2");

  struct ArrowSchema schema;
  rc = sqlite3_arrow_schema_from_stmt(pStmt, SQLITE_ARROW_STRING_FALLBACK, &schema);
  TEST_ASSERT(rc == SQLITE_OK, "schema fallback");
  TEST_ASSERT(strcmp(schema.children[1]->format, "u") == 0, "col 1 must fallback to 'u'");
  sqlite3_arrow_schema_release(&schema);
  sqlite3_finalize(pStmt);

  printf("test_flags_behavior PASSED\n");
}

static void test_dml_returning_no_double_write(sqlite3 *db){
  printf("Running test_dml_returning_no_double_write...\n");
  char *zErrMsg = NULL;
  int rc = sqlite3_exec(db, 
    "CREATE TABLE t_returning(id INTEGER PRIMARY KEY, name TEXT);"
    "DELETE FROM t_returning;", 
    NULL, NULL, &zErrMsg);
  TEST_ASSERT(rc == SQLITE_OK, "setup t_returning");

  /* Prepare an INSERT ... RETURNING with an expression (lower(name)) where decltype == NULL */
  sqlite3_stmt *pStmt = NULL;
  rc = sqlite3_prepare_v2(db, 
    "INSERT INTO t_returning(name) VALUES ('ORD-001') RETURNING id, lower(name);", 
    -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare INSERT RETURNING");

  /* Statement is non-readonly */
  TEST_ASSERT(sqlite3_stmt_readonly(pStmt) == 0, "statement must not be readonly");

  /* Export via ArrowArrayStream */
  struct ArrowArrayStream stream;
  rc = sqlite3_arrow_export(pStmt, 10, 0, &stream);
  TEST_ASSERT(rc == SQLITE_OK, "arrow_export on DML RETURNING");

  struct ArrowArray batch;
  rc = stream.get_next(&stream, &batch);
  TEST_ASSERT(rc == 0, "get_next failed");
  TEST_ASSERT(batch.length == 1, "must return exactly 1 row");

  sqlite3_arrow_array_release(&batch);
  sqlite3_arrow_stream_release(&stream);
  sqlite3_finalize(pStmt);

  /* Verify database state: MUST contain exactly 1 row (NO DOUBLE WRITE!) */
  sqlite3_stmt *pCount = NULL;
  rc = sqlite3_prepare_v2(db, "SELECT count(*) FROM t_returning;", -1, &pCount, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare count");
  TEST_ASSERT(sqlite3_step(pCount) == SQLITE_ROW, "step count");
  int count = sqlite3_column_int(pCount, 0);
  TEST_ASSERT(count == 1, "t_returning must contain exactly 1 row (no double-write occurred)");
  sqlite3_finalize(pCount);

  printf("test_dml_returning_no_double_write PASSED (Verified count == 1)\n");
}

static void test_intreal_and_zeroblob(sqlite3 *db){
  printf("Running test_intreal_and_zeroblob...\n");
  char *zErrMsg = NULL;
  int rc = sqlite3_exec(db,
    "CREATE TABLE t_robust(r_val REAL, b_val BLOB);"
    "INSERT INTO t_robust VALUES (42.0, zeroblob(16));",
    NULL, NULL, &zErrMsg);
  TEST_ASSERT(rc == SQLITE_OK, zErrMsg ? zErrMsg : "setup t_robust");

  sqlite3_stmt *pStmt = NULL;
  rc = sqlite3_prepare_v2(db, "SELECT r_val, b_val FROM t_robust", -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare t_robust");

  struct ArrowSchema schema;
  rc = sqlite3_arrow_schema_from_stmt(pStmt, 0, &schema);
  TEST_ASSERT(rc == SQLITE_OK, "schema extraction failed");
  TEST_ASSERT(schema.n_children == 2, "2 cols expected");
  TEST_ASSERT(strcmp(schema.children[0]->format, "g") == 0, "r_val must be 'g' (float64)");
  TEST_ASSERT(strcmp(schema.children[1]->format, "z") == 0, "b_val must be 'z' (blob)");
  sqlite3_arrow_schema_release(&schema);

  struct ArrowArray batch;
  rc = sqlite3_step_arrow_batch(pStmt, 10, SQLITE_ARROW_STRICT_TYPES, &batch, NULL);
  TEST_ASSERT(rc == SQLITE_ROW || rc == SQLITE_DONE, "step_arrow_batch failed under strict types");
  TEST_ASSERT(batch.length == 1, "1 row expected");

  /* Verify r_val float64 value */
  const double *rVals = (const double*)batch.children[0]->buffers[1];
  TEST_ASSERT(rVals[0] == 42.0, "r_val must be 42.0");

  /* Verify b_val blob length and content (16 zero bytes) */
  const int32_t *bOffsets = (const int32_t*)batch.children[1]->buffers[1];
  const char *bData = (const char*)batch.children[1]->buffers[2];
  int bLen = bOffsets[1] - bOffsets[0];
  TEST_ASSERT(bLen == 16, "blob length must be 16");
  for(int i = 0; i < 16; i++){
    TEST_ASSERT(bData[bOffsets[0] + i] == 0, "zeroblob byte must be 0");
  }

  sqlite3_arrow_array_release(&batch);
  sqlite3_finalize(pStmt);
  printf("test_intreal_and_zeroblob PASSED\n");
}

static void test_utf16_encoding(void){
  printf("Running test_utf16_encoding...\n");
  sqlite3 *db16 = NULL;
  int rc = sqlite3_open(":memory:", &db16);
  TEST_ASSERT(rc == SQLITE_OK, "open db16");

  char *zErrMsg = NULL;
  rc = sqlite3_exec(db16,
    "PRAGMA encoding = 'UTF-16le';"
    "CREATE TABLE t_u16(msg TEXT);"
    "INSERT INTO t_u16 VALUES ('Hello UTF-16 World!');",
    NULL, NULL, &zErrMsg);
  TEST_ASSERT(rc == SQLITE_OK, zErrMsg ? zErrMsg : "setup db16");

  sqlite3_stmt *pStmt = NULL;
  rc = sqlite3_prepare_v2(db16, "SELECT msg FROM t_u16", -1, &pStmt, NULL);
  TEST_ASSERT(rc == SQLITE_OK, "prepare db16");

  struct ArrowArray batch;
  rc = sqlite3_step_arrow_batch(pStmt, 10, 0, &batch, NULL);
  TEST_ASSERT(rc == SQLITE_ROW || rc == SQLITE_DONE, "step_arrow_batch on UTF-16 db");
  TEST_ASSERT(batch.length == 1, "1 row expected");

  const int32_t *offsets = (const int32_t*)batch.children[0]->buffers[1];
  const char *data = (const char*)batch.children[0]->buffers[2];
  int len = offsets[1] - offsets[0];
  TEST_ASSERT(len == 19, "UTF-8 string length should be 19");
  TEST_ASSERT(strncmp(data + offsets[0], "Hello UTF-16 World!", 19) == 0, "UTF-8 conversion verified");

  sqlite3_arrow_array_release(&batch);
  sqlite3_finalize(pStmt);
  sqlite3_close(db16);
  printf("test_utf16_encoding PASSED\n");
}

int main(void){
  printf("Starting SQLite Arrow Export Test Suite...\n");
  sqlite3 *db = NULL;
  int rc = sqlite3_open(":memory:", &db);
  TEST_ASSERT(rc == SQLITE_OK, "failed to open in-memory db");

  test_schema_inference(db);
  test_batch_and_stream(db);
  test_flags_behavior(db);
  test_dml_returning_no_double_write(db);
  test_intreal_and_zeroblob(db);

  sqlite3_close(db);

  test_utf16_encoding();

  printf("ALL ARROW TESTS PASSED SUCCESSFULLY!\n");
  return 0;
}
