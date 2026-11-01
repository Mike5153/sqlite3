/*
** 2026-11-01
**
** High-precision performance benchmark for SQLite native Apache Arrow export.
** Compares:
**   1. Traditional Tuple-at-a-time (sqlite3_step + sqlite3_column_*)
**   2. Native Arrow Batch & Stream (batch_size = 1024, 4096, 65536)
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sqlite3.h"
#include "sqlite_arrow.h"

static double get_time_sec(void){
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void prepare_test_data(sqlite3 *db, int total_rows){
  printf("Populating %d rows of benchmark data...\n", total_rows);
  char *zErrMsg = NULL;
  
  sqlite3_exec(db, "PRAGMA synchronous = OFF;", NULL, NULL, NULL);
  sqlite3_exec(db, "PRAGMA journal_mode = MEMORY;", NULL, NULL, NULL);
  sqlite3_exec(db, "DROP TABLE IF EXISTS bench_orders;", NULL, NULL, NULL);

  sqlite3_exec(db,
    "CREATE TABLE bench_orders ("
    "  order_id INTEGER PRIMARY KEY,"
    "  user_id INTEGER,"
    "  product_code TEXT,"
    "  amount REAL,"
    "  is_fulfilled BOOL,"
    "  region TEXT"
    ");", NULL, NULL, &zErrMsg);
  if( zErrMsg ){
    fprintf(stderr, "Create table error: %s\n", zErrMsg);
    exit(1);
  }

  sqlite3_exec(db, "BEGIN TRANSACTION;", NULL, NULL, NULL);
  sqlite3_stmt *pInsert = NULL;
  sqlite3_prepare_v2(db, 
    "INSERT INTO bench_orders VALUES (?, ?, ?, ?, ?, ?);", -1, &pInsert, NULL);

  const char *regions[4] = {"NORTH", "SOUTH", "EAST", "WEST"};
  char product_buf[32];

  for(int i = 1; i <= total_rows; i++){
    sqlite3_bind_int64(pInsert, 1, i);
    sqlite3_bind_int64(pInsert, 2, 1000 + (i % 5000));
    snprintf(product_buf, sizeof(product_buf), "SKU-%08d", (i % 20000));
    sqlite3_bind_text(pInsert, 3, product_buf, -1, SQLITE_STATIC);
    sqlite3_bind_double(pInsert, 4, 19.99 + (double)(i % 1000) * 0.5);
    sqlite3_bind_int(pInsert, 5, (i % 2));
    sqlite3_bind_text(pInsert, 6, regions[i % 4], -1, SQLITE_STATIC);

    sqlite3_step(pInsert);
    sqlite3_reset(pInsert);
  }
  sqlite3_finalize(pInsert);
  sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL);
  printf("Data generation complete.\n");
}

/* Benchmark 1: Traditional Tuple-at-a-time ingestion */
static double benchmark_traditional_step(sqlite3 *db, int total_rows){
  sqlite3_stmt *pStmt = NULL;
  int rc = sqlite3_prepare_v2(db, 
    "SELECT order_id, user_id, product_code, amount, is_fulfilled, region FROM bench_orders", 
    -1, &pStmt, NULL);
  if( rc != SQLITE_OK ){
    fprintf(stderr, "Prepare failed\n");
    exit(1);
  }

  /* Dummy accumulators to prevent compiler dead-code elimination */
  int64_t sum_id = 0;
  int64_t sum_user = 0;
  double sum_amount = 0.0;
  int64_t sum_fulfilled = 0;
  size_t total_str_bytes = 0;

  double t0 = get_time_sec();
  int count = 0;

  while( sqlite3_step(pStmt) == SQLITE_ROW ){
    int64_t oid = sqlite3_column_int64(pStmt, 0);
    int64_t uid = sqlite3_column_int64(pStmt, 1);
    const unsigned char *prod = sqlite3_column_text(pStmt, 2);
    int prod_len = sqlite3_column_bytes(pStmt, 2);
    double amt = sqlite3_column_double(pStmt, 3);
    int ful = sqlite3_column_int(pStmt, 4);
    const unsigned char *reg = sqlite3_column_text(pStmt, 5);
    int reg_len = sqlite3_column_bytes(pStmt, 5);

    sum_id += oid;
    sum_user += uid;
    sum_amount += amt;
    sum_fulfilled += ful;
    total_str_bytes += (size_t)(prod_len + reg_len);
    count++;
  }

  double elapsed = get_time_sec() - t0;
  sqlite3_finalize(pStmt);

  (void)sum_id; (void)sum_user; (void)sum_amount; (void)sum_fulfilled; (void)total_str_bytes;
  return elapsed;
}

/* Benchmark 2: Native Arrow Batch Streaming */
static double benchmark_arrow_stream(sqlite3 *db, int total_rows, int batch_size){
  sqlite3_stmt *pStmt = NULL;
  int rc = sqlite3_prepare_v2(db, 
    "SELECT order_id, user_id, product_code, amount, is_fulfilled, region FROM bench_orders", 
    -1, &pStmt, NULL);
  if( rc != SQLITE_OK ){
    fprintf(stderr, "Prepare failed\n");
    exit(1);
  }

  double t0 = get_time_sec();

  struct ArrowArrayStream stream;
  rc = sqlite3_arrow_export(pStmt, batch_size, 0, &stream);
  if( rc != SQLITE_OK ){
    fprintf(stderr, "Arrow export failed\n");
    exit(1);
  }

  struct ArrowSchema schema;
  stream.get_schema(&stream, &schema);
  sqlite3_arrow_schema_release(&schema);

  int64_t rows_read = 0;
  int batch_count = 0;

  while(1){
    struct ArrowArray batch;
    rc = stream.get_next(&stream, &batch);
    if( rc != 0 || batch.release == NULL || batch.length == 0 ){
      break;
    }
    rows_read += batch.length;
    batch_count++;

    /* Release batch memory */
    sqlite3_arrow_array_release(&batch);
  }

  double elapsed = get_time_sec() - t0;
  sqlite3_arrow_stream_release(&stream);
  sqlite3_finalize(pStmt);

  return elapsed;
}

int main(int argc, char **argv){
  int num_rows = 500000;
  if( argc > 1 ){
    num_rows = atoi(argv[1]);
    if( num_rows <= 0 ) num_rows = 500000;
  }

  printf("========================================================================\n");
  printf(" SQLite Native Arrow Batch Export Performance Benchmark\n");
  printf(" Total Dataset Size: %d rows (6 columns: 2x INT64, 2x TEXT, 1x REAL, 1x BOOL)\n", num_rows);
  printf("========================================================================\n\n");

  sqlite3 *db = NULL;
  sqlite3_open(":memory:", &db);

  prepare_test_data(db, num_rows);

  /* Warm up */
  printf("\nWarming up SQLite engine cache...\n");
  benchmark_traditional_step(db, num_rows);

  /* 1. Run Traditional Tuple-at-a-time */
  printf("\n[1/4] Running Traditional sqlite3_step() + sqlite3_column_*() ...\n");
  double t_trad = benchmark_traditional_step(db, num_rows);
  double rps_trad = (double)num_rows / t_trad;
  printf("      Elapsed Time : %.4f s\n", t_trad);
  printf("      Throughput   : %.2f rows/sec\n", rps_trad);

  /* 2. Run Arrow Batch Stream (Batch Size = 1024) */
  printf("\n[2/4] Running Native Arrow Export (batch_size = 1024) ...\n");
  double t_arrow_1k = benchmark_arrow_stream(db, num_rows, 1024);
  double rps_arrow_1k = (double)num_rows / t_arrow_1k;
  printf("      Elapsed Time : %.4f s (Speedup: %.2fx)\n", t_arrow_1k, t_trad / t_arrow_1k);
  printf("      Throughput   : %.2f rows/sec\n", rps_arrow_1k);

  /* 3. Run Arrow Batch Stream (Batch Size = 4096) */
  printf("\n[3/4] Running Native Arrow Export (batch_size = 4096) ...\n");
  double t_arrow_4k = benchmark_arrow_stream(db, num_rows, 4096);
  double rps_arrow_4k = (double)num_rows / t_arrow_4k;
  printf("      Elapsed Time : %.4f s (Speedup: %.2fx)\n", t_arrow_4k, t_trad / t_arrow_4k);
  printf("      Throughput   : %.2f rows/sec\n", rps_arrow_4k);

  /* 4. Run Arrow Batch Stream (Batch Size = 65536) */
  printf("\n[4/4] Running Native Arrow Export (batch_size = 65536) ...\n");
  double t_arrow_64k = benchmark_arrow_stream(db, num_rows, 65536);
  double rps_arrow_64k = (double)num_rows / t_arrow_64k;
  printf("      Elapsed Time : %.4f s (Speedup: %.2fx)\n", t_arrow_64k, t_trad / t_arrow_64k);
  printf("      Throughput   : %.2f rows/sec\n", rps_arrow_64k);

  printf("\n========================================================================\n");
  printf(" SUMMARY PERFORMANCE COMPARISON (%d Rows)\n", num_rows);
  printf("------------------------------------------------------------------------\n");
  printf(" %-32s | %-10s | %-16s | %-8s\n", "Execution Mode", "Latency", "Throughput", "Speedup");
  printf("------------------------------------------------------------------------\n");
  printf(" %-32s | %8.4f s | %12.1f r/s | %6.2fx\n", "Traditional (Row-by-Row)", t_trad, rps_trad, 1.0);
  printf(" %-32s | %8.4f s | %12.1f r/s | %6.2fx\n", "Native Arrow (Batch 1024)", t_arrow_1k, rps_arrow_1k, t_trad / t_arrow_1k);
  printf(" %-32s | %8.4f s | %12.1f r/s | %6.2fx\n", "Native Arrow (Batch 4096)", t_arrow_4k, rps_arrow_4k, t_trad / t_arrow_4k);
  printf(" %-32s | %8.4f s | %12.1f r/s | %6.2fx\n", "Native Arrow (Batch 65536)", t_arrow_64k, rps_arrow_64k, t_trad / t_arrow_64k);
  printf("========================================================================\n");

  sqlite3_close(db);
  return 0;
}
