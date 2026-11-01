/*
** 2026-11-01
**
** The author disclaims copyright to this source code.  In place of
** a legal notice, here is a blessing:
**
**    May you do good and not evil.
**    May you find forgiveness for yourself and forgive others.
**    May you share freely, never taking more than you give.
**
*************************************************************************
**
** This header file defines the native Apache Arrow Batch & Stream Export
** API for SQLite, based on the official Arrow C Data Interface and
** Arrow C Stream Interface.
**
** Zero External Dependencies: Only standard C types are used.
*/
#ifndef SQLITE_ARROW_H
#define SQLITE_ARROW_H

#include <stdint.h>
#include <stddef.h>

#ifndef SQLITE_API
# if defined(SQLITE_EXTERN)
#  define SQLITE_API SQLITE_EXTERN
# else
#  define SQLITE_API
# endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
** =========================================================================
** Apache Arrow C Data Interface & Arrow C Stream Interface
** Specifications: https://arrow.apache.org/docs/format/CDataInterface.html
**                 https://arrow.apache.org/docs/format/CStreamInterface.html
** =========================================================================
*/

#ifndef ARROW_C_DATA_INTERFACE
#define ARROW_C_DATA_INTERFACE

#define ARROW_FLAG_DICTIONARY_ORDERED 1
#define ARROW_FLAG_NULLABLE           2
#define ARROW_FLAG_MAP_KEYS_SORTED    4

struct ArrowSchema {
  /* Format string (e.g. "l"=int64, "g"=float64, "u"=utf8, "z"=binary, "+s"=struct) */
  const char* format;
  /* Field or column name */
  const char* name;
  /* Optional metadata */
  const char* metadata;
  /* Flags (e.g. ARROW_FLAG_NULLABLE) */
  int64_t flags;
  /* Number of children fields (for structs, unions, or root batch schema) */
  int64_t n_children;
  /* Array of pointers to children fields */
  struct ArrowSchema** children;
  /* Dictionary for dictionary-encoded fields (optional) */
  struct ArrowSchema* dictionary;

  /* Release callback to free resources associated with this schema */
  void (*release)(struct ArrowSchema*);
  /* Producer-specific private data */
  void* private_data;
};

struct ArrowArray {
  /* Number of rows/elements in this array/batch */
  int64_t length;
  /* Number of null entries (-1 if unknown) */
  int64_t null_count;
  /* Offset relative to buffer start */
  int64_t offset;
  /* Number of buffer pointers */
  int64_t n_buffers;
  /* Number of children arrays (for structs/RecordBatch) */
  int64_t n_children;
  /* Pointers to raw data buffers (0: validity bitmap, 1: values or offsets, 2: data) */
  const void** buffers;
  /* Pointers to children arrays */
  struct ArrowArray** children;
  /* Dictionary for dictionary-encoded array (optional) */
  struct ArrowArray* dictionary;

  /* Release callback to free resources associated with this array */
  void (*release)(struct ArrowArray*);
  /* Producer-specific private data */
  void* private_data;
};

#endif /* ARROW_C_DATA_INTERFACE */

#ifndef ARROW_C_STREAM_INTERFACE
#define ARROW_C_STREAM_INTERFACE

struct ArrowArrayStream {
  /* Get the schema for this stream. Returns 0 on success, or an error code. */
  int (*get_schema)(struct ArrowArrayStream* stream, struct ArrowSchema* out_schema);

  /* Get the next batch in the stream.
  ** Returns 0 on success. If stream reached end-of-data, out_array->release is NULL
  ** or out_array->length is 0.
  */
  int (*get_next)(struct ArrowArrayStream* stream, struct ArrowArray* out_array);

  /* Get error message for the last operation, or NULL if no error occurred. */
  const char* (*get_last_error)(struct ArrowArrayStream* stream);

  /* Release callback: called when the consumer is done with the stream */
  void (*release)(struct ArrowArrayStream* stream);

  /* Producer-specific private data */
  void* private_data;
};

#endif /* ARROW_C_STREAM_INTERFACE */

/*
** =========================================================================
** SQLite Arrow Options & Flags
** =========================================================================
*/
#define SQLITE_ARROW_DEFAULT           0x0000
#define SQLITE_ARROW_STRICT_TYPES      0x0001 /* Error on type mismatch rather than adapt */
#define SQLITE_ARROW_STRING_FALLBACK   0x0002 /* Fall back to UTF-8 string on mixed types */
#define SQLITE_ARROW_FAST_SCAN         0x0004 /* Reserved for Phase 3: B-Tree direct page scan */

/* Default batch size if 0 or negative specified */
#define SQLITE_ARROW_DEFAULT_BATCH_SIZE 4096

/* Forward declarations */
typedef struct sqlite3_stmt sqlite3_stmt;

/*
** =========================================================================
** SQLite Arrow Export Public APIs
** =========================================================================
*/

/*
** Initialize and export an ArrowArrayStream from a prepared statement (sqlite3_stmt*).
**
** The returned stream can be directly passed to Python PyArrow, DuckDB, Polars,
** or any Arrow-compliant consumer via the Arrow C Stream Interface.
**
** Parameters:
**   pStmt:      A compiled SQLite statement.
**   batch_size: Number of rows per batch chunk (e.g. 4096 or 65536).
**               If <= 0, SQLITE_ARROW_DEFAULT_BATCH_SIZE is used.
**   flags:      Bitwise OR of SQLITE_ARROW_* options.
**   out_stream: Destination ArrowArrayStream struct.
**
** Returns:
**   SQLITE_OK on success, or SQLite error code on failure.
*/
SQLITE_API int sqlite3_arrow_export(
  sqlite3_stmt *pStmt,
  int batch_size,
  unsigned int flags,
  struct ArrowArrayStream *out_stream
);

/*
** Extract a single ArrowArray RecordBatch and optional ArrowSchema from a statement.
**
** Parameters:
**   pStmt:      A compiled SQLite statement.
**   batch_size: Maximum rows to read into this batch.
**   flags:      Bitwise OR of SQLITE_ARROW_* options.
**   out_array:  Destination ArrowArray struct (RecordBatch).
**   out_schema: Optional destination ArrowSchema struct (can be NULL).
**
** Returns:
**   SQLITE_ROW  if rows were read into out_array.
**   SQLITE_DONE if no rows were read (end of result set).
**   SQLite error code on failure.
*/
SQLITE_API int sqlite3_step_arrow_batch(
  sqlite3_stmt *pStmt,
  int batch_size,
  unsigned int flags,
  struct ArrowArray *out_array,
  struct ArrowSchema *out_schema
);

/*
** Inspect the result schema of a prepared statement and construct an ArrowSchema.
**
** Parameters:
**   pStmt:      A compiled SQLite statement.
**   flags:      Bitwise OR of SQLITE_ARROW_* options.
**   out_schema: Destination ArrowSchema struct.
**
** Returns:
**   SQLITE_OK on success, or SQLite error code on failure.
*/
SQLITE_API int sqlite3_arrow_schema_from_stmt(
  sqlite3_stmt *pStmt,
  unsigned int flags,
  struct ArrowSchema *out_schema
);

/*
** Helper routines to safely release Arrow structures allocated by SQLite.
*/
SQLITE_API void sqlite3_arrow_schema_release(struct ArrowSchema *schema);
SQLITE_API void sqlite3_arrow_array_release(struct ArrowArray *array);
SQLITE_API void sqlite3_arrow_stream_release(struct ArrowArrayStream *stream);

#ifdef __cplusplus
}
#endif

#endif /* SQLITE_ARROW_H */
