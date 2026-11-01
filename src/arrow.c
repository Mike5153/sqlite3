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
** Implementation of the native Apache Arrow Batch and Stream Export API
** for SQLite3.
**
** Complies with the Apache Arrow C Data Interface and C Stream Interface.
*/
#if defined(SQLITE_CORE)
# include "sqliteInt.h"
#else
# include "sqlite3.h"
#endif

#include "sqlite_arrow.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>

/* Internal type enumeration */
enum SQLiteArrowType {
  SQLITE_ARROW_TYPE_INT64 = 1,
  SQLITE_ARROW_TYPE_FLOAT64 = 2,
  SQLITE_ARROW_TYPE_TEXT = 3,
  SQLITE_ARROW_TYPE_BLOB = 4,
  SQLITE_ARROW_TYPE_BOOL = 5
};

/* Case-insensitive string search helper */
static int contains_ci(const char *haystack, const char *needle){
  if( !haystack || !needle ) return 0;
  size_t nlen = strlen(needle);
  size_t hlen = strlen(haystack);
  if( nlen > hlen ) return 0;
  for(size_t i = 0; i <= hlen - nlen; i++){
    size_t j = 0;
    while( j < nlen && tolower((unsigned char)haystack[i+j]) == tolower((unsigned char)needle[j]) ){
      j++;
    }
    if( j == nlen ) return 1;
  }
  return 0;
}

/* Duplicate string using SQLite memory allocator */
static char *arrow_strdup(const char *src){
  if( !src ) return NULL;
  size_t len = strlen(src);
  char *dst = (char*)sqlite3_malloc64((sqlite3_uint64)(len + 1));
  if( dst ){
    memcpy(dst, src, len + 1);
  }
  return dst;
}

/* Infer Arrow type from column declaration or current data */
static int infer_column_type(sqlite3_stmt *pStmt, int iCol){
  const char *decl = sqlite3_column_decltype(pStmt, iCol);
  if( decl ){
    if( contains_ci(decl, "INT") || contains_ci(decl, "ROWID") ){
      return SQLITE_ARROW_TYPE_INT64;
    }
    if( contains_ci(decl, "REAL") || contains_ci(decl, "FLOAT") || contains_ci(decl, "DOUB") ){
      return SQLITE_ARROW_TYPE_FLOAT64;
    }
    if( contains_ci(decl, "CHAR") || contains_ci(decl, "CLOB") || contains_ci(decl, "TEXT") || contains_ci(decl, "STRING") ){
      return SQLITE_ARROW_TYPE_TEXT;
    }
    if( contains_ci(decl, "BLOB") ){
      return SQLITE_ARROW_TYPE_BLOB;
    }
    if( contains_ci(decl, "BOOL") ){
      return SQLITE_ARROW_TYPE_BOOL;
    }
  }

  /* Fallback: inspect actual value type of first available row */
  int val_type = sqlite3_column_type(pStmt, iCol);
  switch( val_type ){
    case SQLITE_INTEGER: return SQLITE_ARROW_TYPE_INT64;
    case SQLITE_FLOAT:   return SQLITE_ARROW_TYPE_FLOAT64;
    case SQLITE_BLOB:    return SQLITE_ARROW_TYPE_BLOB;
    case SQLITE_TEXT:
    default:             return SQLITE_ARROW_TYPE_TEXT;
  }
}

static const char *get_format_for_type(int arrow_type){
  switch( arrow_type ){
    case SQLITE_ARROW_TYPE_INT64:   return "l";
    case SQLITE_ARROW_TYPE_FLOAT64: return "g";
    case SQLITE_ARROW_TYPE_BLOB:    return "z";
    case SQLITE_ARROW_TYPE_BOOL:    return "b";
    case SQLITE_ARROW_TYPE_TEXT:
    default:                        return "u";
  }
}

/*
** =========================================================================
** ArrowSchema Lifecycle & Building
** =========================================================================
*/

static void arrow_schema_child_release(struct ArrowSchema *schema){
  if( !schema || !schema->release ) return;
  if( schema->format ) sqlite3_free((void*)schema->format);
  if( schema->name ) sqlite3_free((void*)schema->name);
  if( schema->metadata ) sqlite3_free((void*)schema->metadata);
  schema->release = NULL;
}

static void arrow_schema_root_release(struct ArrowSchema *schema){
  if( !schema || !schema->release ) return;
  if( schema->children ){
    for(int64_t i = 0; i < schema->n_children; i++){
      struct ArrowSchema *child = schema->children[i];
      if( child ){
        if( child->release ){
          child->release(child);
        }
        sqlite3_free(child);
      }
    }
    sqlite3_free(schema->children);
    schema->children = NULL;
  }
  if( schema->format ) sqlite3_free((void*)schema->format);
  if( schema->name ) sqlite3_free((void*)schema->name);
  if( schema->metadata ) sqlite3_free((void*)schema->metadata);
  schema->release = NULL;
}

SQLITE_API int sqlite3_arrow_schema_from_stmt(
  sqlite3_stmt *pStmt,
  unsigned int flags,
  struct ArrowSchema *out_schema
){
  if( !pStmt || !out_schema ) return SQLITE_MISUSE;

  int nCols = sqlite3_column_count(pStmt);
  if( nCols < 0 ) return SQLITE_ERROR;

  memset(out_schema, 0, sizeof(struct ArrowSchema));
  out_schema->format = arrow_strdup("+s"); /* Arrow struct representing the RecordBatch */
  out_schema->name = arrow_strdup("");
  out_schema->flags = 0;
  out_schema->n_children = nCols;

  if( nCols > 0 ){
    out_schema->children = (struct ArrowSchema**)sqlite3_malloc64(sizeof(struct ArrowSchema*) * nCols);
    if( !out_schema->children ){
      arrow_schema_root_release(out_schema);
      return SQLITE_NOMEM;
    }
    memset(out_schema->children, 0, sizeof(struct ArrowSchema*) * nCols);

    for(int i = 0; i < nCols; i++){
      struct ArrowSchema *child = (struct ArrowSchema*)sqlite3_malloc64(sizeof(struct ArrowSchema));
      if( !child ){
        arrow_schema_root_release(out_schema);
        return SQLITE_NOMEM;
      }
      memset(child, 0, sizeof(struct ArrowSchema));

      const char *colName = sqlite3_column_name(pStmt, i);
      child->name = arrow_strdup(colName ? colName : "");
      
      int colType = infer_column_type(pStmt, i);
      child->format = arrow_strdup(get_format_for_type(colType));
      child->flags = ARROW_FLAG_NULLABLE;
      child->n_children = 0;
      child->children = NULL;
      child->dictionary = NULL;
      child->release = arrow_schema_child_release;

      out_schema->children[i] = child;
    }
  }

  out_schema->release = arrow_schema_root_release;
  return SQLITE_OK;
}

SQLITE_API void sqlite3_arrow_schema_release(struct ArrowSchema *schema){
  if( schema && schema->release ){
    schema->release(schema);
  }
}

/*
** =========================================================================
** Column Buffer Builders & RecordBatch Packing
** =========================================================================
*/

typedef struct {
  int arrow_type;
  uint8_t *validity;       /* Buffer 0 */
  int64_t null_count;
  
  /* Buffer 1 for fixed-width (Int64 / Double / Bool) */
  void *values;
  
  /* Buffers for variable-width (Text / Blob) */
  int32_t *offsets;        /* Buffer 1 for varlen (capacity: max_rows + 1) */
  char *data;              /* Buffer 2 for varlen */
  int64_t data_cap;
  int64_t data_len;
} ArrowColWriter;

static int init_col_writer(ArrowColWriter *pCol, int arrow_type, int max_rows){
  memset(pCol, 0, sizeof(ArrowColWriter));
  pCol->arrow_type = arrow_type;
  
  /* Validity bitmap: 1 bit per row, rounded up to byte */
  size_t bitmap_bytes = (size_t)((max_rows + 7) / 8);
  if( bitmap_bytes == 0 ) bitmap_bytes = 1;
  pCol->validity = (uint8_t*)sqlite3_malloc64((sqlite3_uint64)bitmap_bytes);
  if( !pCol->validity ) return SQLITE_NOMEM;
  /* Default all to valid (1) */
  memset(pCol->validity, 0xFF, bitmap_bytes);

  switch( arrow_type ){
    case SQLITE_ARROW_TYPE_INT64:
      pCol->values = sqlite3_malloc64((sqlite3_uint64)(max_rows * sizeof(int64_t)));
      if( !pCol->values ) return SQLITE_NOMEM;
      break;
    case SQLITE_ARROW_TYPE_FLOAT64:
      pCol->values = sqlite3_malloc64((sqlite3_uint64)(max_rows * sizeof(double)));
      if( !pCol->values ) return SQLITE_NOMEM;
      break;
    case SQLITE_ARROW_TYPE_BOOL:
      pCol->values = sqlite3_malloc64((sqlite3_uint64)(max_rows * sizeof(uint8_t)));
      if( !pCol->values ) return SQLITE_NOMEM;
      break;
    case SQLITE_ARROW_TYPE_TEXT:
    case SQLITE_ARROW_TYPE_BLOB:
      pCol->offsets = (int32_t*)sqlite3_malloc64((sqlite3_uint64)((max_rows + 1) * sizeof(int32_t)));
      if( !pCol->offsets ) return SQLITE_NOMEM;
      pCol->offsets[0] = 0;
      /* Initial data buffer */
      pCol->data_cap = (int64_t)max_rows * 16 + 64;
      pCol->data = (char*)sqlite3_malloc64((sqlite3_uint64)pCol->data_cap);
      if( !pCol->data ) return SQLITE_NOMEM;
      pCol->data_len = 0;
      break;
  }
  return SQLITE_OK;
}

static void free_col_writer_buffers(ArrowColWriter *pCol){
  if( pCol->validity ) sqlite3_free(pCol->validity);
  if( pCol->values ) sqlite3_free(pCol->values);
  if( pCol->offsets ) sqlite3_free(pCol->offsets);
  if( pCol->data ) sqlite3_free(pCol->data);
}

/* Write a single cell into column buffer */
static int write_cell(ArrowColWriter *pCol, int64_t row, sqlite3_stmt *pStmt, int iCol){
  int val_type = sqlite3_column_type(pStmt, iCol);
  if( val_type == SQLITE_NULL ){
    /* Mark bit as 0 */
    pCol->validity[row >> 3] &= (uint8_t)~(1 << (row & 7));
    pCol->null_count++;
    if( pCol->offsets ){
      pCol->offsets[row + 1] = (int32_t)pCol->data_len;
    }
    return SQLITE_OK;
  }

  /* Non-null cell */
  switch( pCol->arrow_type ){
    case SQLITE_ARROW_TYPE_INT64: {
      int64_t v = sqlite3_column_int64(pStmt, iCol);
      ((int64_t*)pCol->values)[row] = v;
      break;
    }
    case SQLITE_ARROW_TYPE_FLOAT64: {
      double v = sqlite3_column_double(pStmt, iCol);
      ((double*)pCol->values)[row] = v;
      break;
    }
    case SQLITE_ARROW_TYPE_BOOL: {
      int v = sqlite3_column_int(pStmt, iCol);
      ((uint8_t*)pCol->values)[row] = (v != 0) ? 1 : 0;
      break;
    }
    case SQLITE_ARROW_TYPE_TEXT: {
      const unsigned char *text = sqlite3_column_text(pStmt, iCol);
      int bytes = sqlite3_column_bytes(pStmt, iCol);
      if( !text ){ bytes = 0; }
      if( pCol->data_len + bytes > pCol->data_cap ){
        int64_t new_cap = (pCol->data_cap * 3) / 2 + bytes + 1024;
        char *new_buf = (char*)sqlite3_realloc64(pCol->data, (sqlite3_uint64)new_cap);
        if( !new_buf ) return SQLITE_NOMEM;
        pCol->data = new_buf;
        pCol->data_cap = new_cap;
      }
      if( bytes > 0 ){
        memcpy(pCol->data + pCol->data_len, text, (size_t)bytes);
      }
      pCol->data_len += bytes;
      pCol->offsets[row + 1] = (int32_t)pCol->data_len;
      break;
    }
    case SQLITE_ARROW_TYPE_BLOB: {
      const void *blob = sqlite3_column_blob(pStmt, iCol);
      int bytes = sqlite3_column_bytes(pStmt, iCol);
      if( !blob ){ bytes = 0; }
      if( pCol->data_len + bytes > pCol->data_cap ){
        int64_t new_cap = (pCol->data_cap * 3) / 2 + bytes + 1024;
        char *new_buf = (char*)sqlite3_realloc64(pCol->data, (sqlite3_uint64)new_cap);
        if( !new_buf ) return SQLITE_NOMEM;
        pCol->data = new_buf;
        pCol->data_cap = new_cap;
      }
      if( bytes > 0 ){
        memcpy(pCol->data + pCol->data_len, blob, (size_t)bytes);
      }
      pCol->data_len += bytes;
      pCol->offsets[row + 1] = (int32_t)pCol->data_len;
      break;
    }
  }
  return SQLITE_OK;
}

/*
** =========================================================================
** ArrowArray Lifecycle & Release Callbacks
** =========================================================================
*/

/* Release callback for leaf column ArrowArray */
static void arrow_array_child_release(struct ArrowArray *array){
  if( !array || !array->release ) return;
  if( array->buffers ){
    for(int64_t i = 0; i < array->n_buffers; i++){
      if( array->buffers[i] ){
        sqlite3_free((void*)array->buffers[i]);
      }
    }
    sqlite3_free((void*)array->buffers);
    array->buffers = NULL;
  }
  array->release = NULL;
}

/* Release callback for root RecordBatch ArrowArray */
static void arrow_array_root_release(struct ArrowArray *array){
  if( !array || !array->release ) return;
  if( array->children ){
    for(int64_t i = 0; i < array->n_children; i++){
      struct ArrowArray *child = array->children[i];
      if( child ){
        if( child->release ){
          child->release(child);
        }
        sqlite3_free(child);
      }
    }
    sqlite3_free(array->children);
    array->children = NULL;
  }
  if( array->buffers ){
    sqlite3_free((void*)array->buffers);
    array->buffers = NULL;
  }
  array->release = NULL;
}

SQLITE_API void sqlite3_arrow_array_release(struct ArrowArray *array){
  if( array && array->release ){
    array->release(array);
  }
}

/*
** =========================================================================
** Batch Extraction Core: sqlite3_step_arrow_batch
** =========================================================================
*/

SQLITE_API int sqlite3_step_arrow_batch(
  sqlite3_stmt *pStmt,
  int batch_size,
  unsigned int flags,
  struct ArrowArray *out_array,
  struct ArrowSchema *out_schema
){
  if( !pStmt || !out_array ) return SQLITE_MISUSE;
  if( batch_size <= 0 ) batch_size = SQLITE_ARROW_DEFAULT_BATCH_SIZE;

  int nCols = sqlite3_column_count(pStmt);
  if( nCols < 0 ) return SQLITE_ERROR;

  /* If caller requested schema as well, generate it */
  if( out_schema ){
    int rc = sqlite3_arrow_schema_from_stmt(pStmt, flags, out_schema);
    if( rc != SQLITE_OK ) return rc;
  }

  memset(out_array, 0, sizeof(struct ArrowArray));

  /* Allocate column writers */
  ArrowColWriter *writers = (ArrowColWriter*)sqlite3_malloc64(sizeof(ArrowColWriter) * (nCols > 0 ? nCols : 1));
  if( !writers ) return SQLITE_NOMEM;

  for(int i = 0; i < nCols; i++){
    int colType = infer_column_type(pStmt, i);
    int rc = init_col_writer(&writers[i], colType, batch_size);
    if( rc != SQLITE_OK ){
      for(int j = 0; j <= i; j++) free_col_writer_buffers(&writers[j]);
      sqlite3_free(writers);
      return rc;
    }
  }

  /* Ingestion loop */
  int64_t rows_read = 0;
  int step_rc = SQLITE_DONE;

  while( rows_read < batch_size ){
    step_rc = sqlite3_step(pStmt);
    if( step_rc == SQLITE_ROW ){
      for(int i = 0; i < nCols; i++){
        int rc = write_cell(&writers[i], rows_read, pStmt, i);
        if( rc != SQLITE_OK ){
          for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
          sqlite3_free(writers);
          return rc;
        }
      }
      rows_read++;
    } else {
      break;
    }
  }

  if( step_rc != SQLITE_ROW && step_rc != SQLITE_DONE ){
    for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
    sqlite3_free(writers);
    return step_rc;
  }

  if( rows_read == 0 ){
    /* No rows available (reached end of query) */
    for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
    sqlite3_free(writers);
    out_array->release = NULL;
    out_array->length = 0;
    return SQLITE_DONE;
  }

  /* Assemble out_array (RecordBatch) */
  out_array->length = rows_read;
  out_array->null_count = 0;
  out_array->offset = 0;
  out_array->n_buffers = 0;
  out_array->buffers = NULL;
  out_array->n_children = nCols;

  if( nCols > 0 ){
    out_array->children = (struct ArrowArray**)sqlite3_malloc64(sizeof(struct ArrowArray*) * nCols);
    if( !out_array->children ){
      for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
      sqlite3_free(writers);
      return SQLITE_NOMEM;
    }
    memset(out_array->children, 0, sizeof(struct ArrowArray*) * nCols);

    for(int i = 0; i < nCols; i++){
      struct ArrowArray *child = (struct ArrowArray*)sqlite3_malloc64(sizeof(struct ArrowArray));
      if( !child ){
        arrow_array_root_release(out_array);
        for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
        sqlite3_free(writers);
        return SQLITE_NOMEM;
      }
      memset(child, 0, sizeof(struct ArrowArray));

      child->length = rows_read;
      child->null_count = writers[i].null_count;
      child->offset = 0;
      child->n_children = 0;
      child->children = NULL;
      child->dictionary = NULL;

      if( writers[i].arrow_type == SQLITE_ARROW_TYPE_TEXT || writers[i].arrow_type == SQLITE_ARROW_TYPE_BLOB ){
        child->n_buffers = 3;
        child->buffers = (const void**)sqlite3_malloc64(sizeof(void*) * 3);
        if( !child->buffers ){
          sqlite3_free(child);
          arrow_array_root_release(out_array);
          for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
          sqlite3_free(writers);
          return SQLITE_NOMEM;
        }
        child->buffers[0] = writers[i].validity;
        child->buffers[1] = writers[i].offsets;
        child->buffers[2] = writers[i].data;
      } else {
        child->n_buffers = 2;
        child->buffers = (const void**)sqlite3_malloc64(sizeof(void*) * 2);
        if( !child->buffers ){
          sqlite3_free(child);
          arrow_array_root_release(out_array);
          for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
          sqlite3_free(writers);
          return SQLITE_NOMEM;
        }
        child->buffers[0] = writers[i].validity;
        child->buffers[1] = writers[i].values;
      }

      child->release = arrow_array_child_release;
      out_array->children[i] = child;
    }
  }

  out_array->release = arrow_array_root_release;
  sqlite3_free(writers);

  return (step_rc == SQLITE_ROW) ? SQLITE_ROW : SQLITE_DONE;
}

/*
** =========================================================================
** ArrowArrayStream Driver Implementation
** =========================================================================
*/

typedef struct {
  sqlite3_stmt *pStmt;
  int batch_size;
  unsigned int flags;
  int is_done;
  char last_error[256];
} SQLiteArrowStreamContext;

static int stream_get_schema(struct ArrowArrayStream *stream, struct ArrowSchema *out_schema){
  if( !stream || !stream->private_data || !out_schema ) return -1;
  SQLiteArrowStreamContext *ctx = (SQLiteArrowStreamContext*)stream->private_data;
  int rc = sqlite3_arrow_schema_from_stmt(ctx->pStmt, ctx->flags, out_schema);
  if( rc != SQLITE_OK ){
    snprintf(ctx->last_error, sizeof(ctx->last_error), "Failed to extract schema from statement: rc=%d", rc);
    return rc;
  }
  return 0;
}

static int stream_get_next(struct ArrowArrayStream *stream, struct ArrowArray *out_array){
  if( !stream || !stream->private_data || !out_array ) return -1;
  SQLiteArrowStreamContext *ctx = (SQLiteArrowStreamContext*)stream->private_data;
  
  if( ctx->is_done ){
    /* Stream exhausted: release is set to NULL */
    memset(out_array, 0, sizeof(struct ArrowArray));
    out_array->release = NULL;
    out_array->length = 0;
    return 0;
  }

  int rc = sqlite3_step_arrow_batch(ctx->pStmt, ctx->batch_size, ctx->flags, out_array, NULL);
  if( rc == SQLITE_DONE ){
    ctx->is_done = 1;
    /* If rows were read in the last batch, out_array->release will be non-NULL and length > 0.
    ** Next call to get_next will return release == NULL.
    */
    return 0;
  } else if( rc == SQLITE_ROW ){
    return 0;
  } else {
    snprintf(ctx->last_error, sizeof(ctx->last_error), "Error reading batch: sqlite_rc=%d", rc);
    return rc;
  }
}

static const char *stream_get_last_error(struct ArrowArrayStream *stream){
  if( !stream || !stream->private_data ) return "Invalid stream";
  SQLiteArrowStreamContext *ctx = (SQLiteArrowStreamContext*)stream->private_data;
  return ctx->last_error[0] ? ctx->last_error : NULL;
}

static void stream_release(struct ArrowArrayStream *stream){
  if( !stream || !stream->release ) return;
  if( stream->private_data ){
    sqlite3_free(stream->private_data);
    stream->private_data = NULL;
  }
  stream->release = NULL;
}

SQLITE_API void sqlite3_arrow_stream_release(struct ArrowArrayStream *stream){
  if( stream && stream->release ){
    stream->release(stream);
  }
}

SQLITE_API int sqlite3_arrow_export(
  sqlite3_stmt *pStmt,
  int batch_size,
  unsigned int flags,
  struct ArrowArrayStream *out_stream
){
  if( !pStmt || !out_stream ) return SQLITE_MISUSE;

  SQLiteArrowStreamContext *ctx = (SQLiteArrowStreamContext*)sqlite3_malloc64(sizeof(SQLiteArrowStreamContext));
  if( !ctx ) return SQLITE_NOMEM;

  memset(ctx, 0, sizeof(SQLiteArrowStreamContext));
  ctx->pStmt = pStmt;
  ctx->batch_size = (batch_size > 0) ? batch_size : SQLITE_ARROW_DEFAULT_BATCH_SIZE;
  ctx->flags = flags;
  ctx->is_done = 0;

  out_stream->get_schema = stream_get_schema;
  out_stream->get_next = stream_get_next;
  out_stream->get_last_error = stream_get_last_error;
  out_stream->release = stream_release;
  out_stream->private_data = ctx;

  return SQLITE_OK;
}
