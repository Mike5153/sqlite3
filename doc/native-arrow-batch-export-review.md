# SQLite3 Apache Arrow 批量导出特性分支评审报告
(Code Review Report: `feat/arrow-batch-export`)

---

## 一、 评审概览

| 项目 | 信息 |
| :--- | :--- |
| **评审分支** | `feat/arrow-batch-export` |
| **评审基准 Commit** | [`db835b0d9fe82c2f247c4841fb485b1fafcbf769`](file:///D:/workspace/opensource/sqlite3) |
| **关联设计文档** | [`doc/native-arrow-batch-export-design.md`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-design.md) |
| **涉及主要文件** | [`src/sqlite_arrow.h`](file:///D:/workspace/opensource/sqlite3/src/sqlite_arrow.h), [`src/arrow.c`](file:///D:/workspace/opensource/sqlite3/src/arrow.c), [`src/sqlite.h.in`](file:///D:/workspace/opensource/sqlite3/src/sqlite.h.in), [`main.mk`](file:///D:/workspace/opensource/sqlite3/main.mk), [`Makefile.msc`](file:///D:/workspace/opensource/sqlite3/Makefile.msc), [`test/arrow_test.c`](file:///D:/workspace/opensource/sqlite3/test/arrow_test.c), [`test/test_arrow.py`](file:///D:/workspace/opensource/sqlite3/test/test_arrow.py) |
| **评审结论** | **Request Changes（需重大修改，暂不建议合并）** |

---

## 二、 总体评价与摘要

该分支旨在通过实现官方 **Apache Arrow C Data Interface** 与 **Arrow C Stream Interface** 规范，解决 SQLite 在海量数据分析导出场景下跨语言 FFI 调用昂贵、逐行解构包装（Tuple-at-a-time）及多次内存复制的核心瓶颈。

### 主要亮点：
1. **技术方向正确**：引入标准 Arrow C ABI 结构体（`ArrowSchema`, `ArrowArray`, `ArrowArrayStream`），保持零第三方库依赖（Zero-Dependency）。
2. **生命周期设计理念契合 Arrow 规范**：使用生产者释放回调（`release` callback）实现内存所有权向宿主消费者（PyArrow / DuckDB / Polars）的移交。
3. **配套设计文档完备**：在 `doc/` 目录下编写了详尽的技术痛点、架构图与演进路线说明。

### 阻碍合并的核心原因（Blockers）：
1. **单元测试断言崩溃，代码未完成自验**：`test/arrow_test.c` 第 36 行直接断言失败，类型推断逻辑在未步进时恒为 NULL 并退化为 TEXT。
2. **违背 Arrow 物理内存布局标准**：`BOOLEAN` 字段未按照规范使用 1-bit 位图压缩，而是存储为 1-byte，消费端读取时数据彻底错位。
3. **批次间 Schema 漂移风险**：未固化流级 Schema，批次间重复推导导致同一 Stream 的不同 RecordBatch 出现类型与 Buffer 数量不一致。
4. **异常路径存在内存泄漏与双重释放**：`sqlite3_step_arrow_batch` 中 child 分配失败时 `out_array->release` 尚未挂载，释放逻辑失效导致已分配列资源完全泄漏。
5. **SQLite Amalgamation 构建断裂**：未更新 `tool/mksqlite3h.tcl` 与 `tool/mksqlite3c.tcl`，导致对外发布的单文件版缺失相关符号且无法通过编译。

---

## 三、 阻碍性缺陷与严重问题（Critical & High Severity）

### 1. 单元测试直接断言失败与类型推断缺陷

* **对应代码**：[`test/arrow_test.c#L28-L36`](file:///D:/workspace/opensource/sqlite3/test/arrow_test.c#L28-L36)、[`src/arrow.c#L67-L96`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L67-L96)
* **复现与现象**：
  在 Linux / WSL 环境编译运行 `test/arrow_test.c` 时，测试在初始 Schema 推断处崩溃：
  ```text
  Starting SQLite Arrow Export Test Suite...
  Running test_schema_inference...
  ASSERTION FAILED: col 0 format should be 'l' (at test/arrow_test.c:36)
  ```
* **根本原因剖析**：
  测试用例使用了表达式查询：
  ```sql
  SELECT 100 AS id, 'hello' AS msg, 3.14 AS val, x'010203' AS bin, NULL AS empty
  ```
  在 SQLite 机制中：
  - `sqlite3_column_decltype(pStmt, iCol)` 仅对直接关联数据表的物理列有效，对常量、表达式、聚合计算列一律返回 `NULL`。
  - 代码在 `decl == NULL` 时退化调用 `sqlite3_column_type(pStmt, iCol)`。
  - 但在调用 `sqlite3_arrow_schema_from_stmt()` 时，**`pStmt` 处于仅 Prepare 尚未 Step 的状态**。在未 Step 的游标上调用 `sqlite3_column_type()` 恒定返回 `SQLITE_NULL`。
  - `infer_column_type()` 中的 `switch` 最终全部落入 `default: return SQLITE_ARROW_TYPE_TEXT;`，所有列均被判定为 UTF-8 文本（Format `"u"`），与测试预期的 `"l"` 断言失败。

---

### 2. 违背 Arrow 官方规范：BOOLEAN 编码布局严重错误

* **对应代码**：[`src/arrow.c#L243-L246`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L243-L246)、[`src/arrow.c#L294-L298`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L294-L298)
* **规范对比**：
  - **Apache Arrow Specification (`format = "b"`)**：布尔类型列由两个缓冲区组成：Buffer 0 为有效性位图（Validity Bitmap），Buffer 1 为**数据位图（Data Bitmap，1 bit per value，低位在前 LSB）**。
  - **当前分支实现**：
    ```c
    case SQLITE_ARROW_TYPE_BOOL:
      pCol->values = sqlite3_malloc64((sqlite3_uint64)(max_rows * sizeof(uint8_t)));
    ...
    ((uint8_t*)pCol->values)[row] = (v != 0) ? 1 : 0;
    ```
* **危害与影响**：
  实现中为每个布尔值分配并存入了一个完整的 `uint8_t` 字节。当外部合规的 Arrow 消费者（如 PyArrow、Polars、DuckDB）消费该 Buffer 时，会将第一个字节的 8 个 bit 视为第 0~7 行的数据，后续字节视为第 8~15 行的数据，**直接造成布尔值严重错位与数据损坏**。

---

### 3. 流式批次间 Schema 漂移与状态机脱节

* **对应代码**：[`src/arrow.c#L420-L428`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L420-L428)、[`src/arrow.c#L552-L588`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L552-L588)
* **问题剖析**：
  Arrow C Stream Interface 要求一个流内的所有 RecordBatch 结构必须与流 Schema 严格一致。
  当前实现中，`sqlite3_step_arrow_batch` 每次被调用时，都在循环最开始为当前批次重新调用 `infer_column_type`：
  1. 对于无显式声明类型的查询（例如动态表或动态表达式），第 1 批次在 step 前推断为 `TEXT`，以 3 个 buffer（`validity`, `offsets`, `data`）格式化。
  2. 当第 1 批读取完毕并挂起后，第 2 批调用 `sqlite3_step_arrow_batch` 时，`pStmt` 正好停留在此前的行上，此时 `sqlite3_column_type` 可能会推断出具体类型（如 `INT64`），以 2 个 buffer（`validity`, `values`）格式化。
  3. **后果**：同一个流产出了异构格式的 Batch，违反了 Arrow C Stream 的基本语义，下游引擎在解析到第 2 批次时会由于 Buffer 数量与 Schema 不匹配而崩溃。

---

### 4. 异常路径下的内存泄漏与双重释放隐患

* **对应代码**：[`src/arrow.c#L483-L528`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L483-L528)
* **代码回溯**：
  ```c
  for(int i = 0; i < nCols; i++){
    struct ArrowArray *child = (struct ArrowArray*)sqlite3_malloc64(sizeof(struct ArrowArray));
    if( !child ){
      arrow_array_root_release(out_array);
      for(int j = 0; j < nCols; j++) free_col_writer_buffers(&writers[j]);
      sqlite3_free(writers);
      return SQLITE_NOMEM;
    }
    // ...
    child->buffers = (const void**)sqlite3_malloc64(sizeof(void*) * 3);
    if( !child->buffers ){
      sqlite3_free(child);
      arrow_array_root_release(out_array);
      // ...
    }
  ```
* **缺陷分析**：
  1. `out_array->release` 直到第 532 行成功完成后才被赋值为 `arrow_array_root_release`。
  2. 在循环中，`out_array->release` 仍为 `NULL`。
  3. 当某一列 `malloc` 失败触发 `arrow_array_root_release(out_array)` 时，释放函数因 `!array->release` **直接提前 return，未释放任何结构**。
  4. 之前已经初始化的 `out_array->children[0..i-1]` 及其 `child->buffers` 彻底发生内存泄漏。
  5. 接着执行 `free_col_writer_buffers(&writers[j])`，而前面的 child 实际上已经接管了 writer 的 buffer 地址，导致内存所有权混乱。

---

### 5. 构建系统未形成闭环，Amalgamation 打包断裂

* **对应代码**：[`src/sqlite.h.in#L11073`](file:///D:/workspace/opensource/sqlite3/src/sqlite.h.in#L11073)、[`main.mk`](file:///D:/workspace/opensource/sqlite3/main.mk)、[`Makefile.msc`](file:///D:/workspace/opensource/sqlite3/Makefile.msc)、[`tool/mksqlite3h.tcl`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3h.tcl)、[`tool/mksqlite3c.tcl`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3c.tcl)
* **问题清单**：
  1. **构建脚本缺失**：修改了 `main.mk` 和 `Makefile.msc`，但忽略了 Linux 官方推荐的 Autotools 模板 [`Makefile.in`](file:///D:/workspace/opensource/sqlite3/Makefile.in)。
  2. **头文件未合并**：在 `src/sqlite.h.in` 中加入了 `#include "sqlite_arrow.h"`，但在 SQLite 生成单头文件分发包的工具 [`tool/mksqlite3h.tcl`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3h.tcl) 中未将 `sqlite_arrow.h` 纳入 `filelist`。外部使用者获得生成的 `sqlite3.h` 后，编译时必定报错提示 `sqlite_arrow.h: No such file or directory`。
  3. **源文件未合并**：[`tool/mksqlite3c.tcl`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3c.tcl) 负责生成 SQLite 最核心的单源文件 `sqlite3.c`。此文件中未添加 `arrow.c`。这意味着所有通过 Amalgamation 编译 SQLite 的下游项目将完全缺失 Arrow 相关的 API 实现，链接时报未定义符号错误。

---

## 四、 中低危问题与规范性缺陷（Medium / Low Severity）

### 1. 标志位未实际生效（No-op Options）
* **对应代码**：[`src/sqlite_arrow.h#L130-L133`](file:///D:/workspace/opensource/sqlite3/src/sqlite_arrow.h#L130-L133)
* 头文件中声明了以下标志位：
  ```c
  #define SQLITE_ARROW_STRICT_TYPES      0x0001
  #define SQLITE_ARROW_STRING_FALLBACK   0x0002
  #define SQLITE_ARROW_FAST_SCAN         0x0004
  ```
  在 `src/arrow.c` 的核心提取和转换逻辑中，`flags` 参数仅被透明传递，没有任何业务逻辑对上述宏进行判断或分流，用户传入相应选项无法得到预期行为。

### 2. 设计文档与实际实现的宣传落差
* **对应代码**：[`doc/native-arrow-batch-export-design.md#L303-L358`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-design.md#L303-L358)
* 设计文档中重点描述了：
  - “直接访问 VDBE 虚拟机当前行的输出寄存器组 `p->pResultSet`，绕过 `sqlite3_step()`”
  - “B-Tree 物理叶子页直通反序列化（Fast-path），绕过 VDBE 字节码引擎”
  - “实现零拷贝导出”
* **客观实际**：
  当前 `src/arrow.c` 实质上仍是在外部循环调用 `sqlite3_step()` 与 `sqlite3_column_*()`，随后将标量数据与字符串逐一复制进连续内存块。这属于经典的“单次紧凑复制（Single-copy）”，而非“零拷贝”或“B-Tree 内核直通”。文档应准确区分当前实现与未来规划，避免对使用者产生误导。

### 3. Python 验证用例形同虚设
* **对应代码**：[`test/test_arrow.py#L76-L88`](file:///D:/workspace/opensource/sqlite3/test/test_arrow.py#L76-L88)
* 脚本仅通过 `ctypes.sizeof` 验证了三个 C 结构体在 64 位平台上的内存大小，既没有加载生成的动态链接库，也没有执行任何查询和导出校验，不具备端到端验证能力。

### 4. Statement 状态残留与资源泄漏隐患
* **对应代码**：[`src/arrow.c#L596-L603`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L596-L603)
* 当调用者提前调用 `stream->release(stream)` 中止读取时，`stream_release` 仅释放了私有 context，未执行 `sqlite3_reset(ctx->pStmt)`。处于活跃执行状态的 Statement 可能导致底层只读事务无法关闭或表锁未能及时释放。

### 5. 变长偏移 2GB 越界未防护
* **对应代码**：[`src/arrow.c#L313-L314`](file:///D:/workspace/opensource/sqlite3/src/arrow.c#L313-L314)
* 标准 Arrow UTF-8 字符串（`"u"`）与二进制（`"z"`）格式要求偏移数组使用 `int32_t`。当单个批次内的字符串累计字节数超过 2GB 时，直接强转 `(int32_t)pCol->data_len` 会发生有符号整数溢出回绕，缺少对 `INT32_MAX` 的边界检查。

---

## 五、 整改建议与代码改进方案

### 建议 1：固化 Stream Schema 与优化类型推导
在 `SQLiteArrowStreamContext` 中缓存已确定的列类型数组，确保流在生命周期内 Schema 绝对不变：
```c
typedef struct {
  sqlite3_stmt *pStmt;
  int batch_size;
  unsigned int flags;
  int is_done;
  int n_cols;
  int *col_types;       /* 固化列类型，禁止逐批次动态推导 */
  char last_error[256];
} SQLiteArrowStreamContext;
```
对于未 step 的表达式列，可在 Schema 生成时优先扫描首行（试探步进并标记回退）或将其统一判定为兼容的 UTF-8 字符串格式。

### 建议 2：合规化布尔类型（Bit-packed Boolean）
将 `ArrowColWriter` 中布尔列的内存分配与写入调整为位图：
```c
case SQLITE_ARROW_TYPE_BOOL: {
  int v = sqlite3_column_int(pStmt, iCol);
  uint8_t *bitmap = (uint8_t*)pCol->values;
  if( v ){
    bitmap[row >> 3] |= (uint8_t)(1 << (row & 7));
  } else {
    bitmap[row >> 3] &= (uint8_t)~(1 << (row & 7));
  }
  break;
}
```

### 建议 3：重构异常清理与所有权时序
建议将 `out_array->release` 在进入组装前设置，或编写专用的回滚释放函数，明确区分 Writer 内部临时缓冲与转移给 ArrowArray 的缓冲所有权：
```c
static void cleanup_batch_writers(ArrowColWriter *writers, int nCols, int transferred_up_to){
  for(int j = 0; j < nCols; j++){
    /* 仅释放尚未移交给 child 的列缓冲区 */
    if( j >= transferred_up_to ){
      free_col_writer_buffers(&writers[j]);
    }
  }
  sqlite3_free(writers);
}
```

### 建议 4：补全构建系统与单文件打包支持
1. 在 `tool/mksqlite3h.tcl` 的 `filelist` 中追加 `$TOP/src/sqlite_arrow.h`。
2. 在 `tool/mksqlite3c.tcl` 中追加 `arrow.c`。
3. 在 `Makefile.in` 中追加 `arrow.o` / `arrow.lo`。

### 建议 5：完善真实的 Python 端到端集成测试
使用 `pyarrow` 标准 C 导入接口替换纯静态测试：
```python
import pyarrow as pa
from pyarrow.cffi import ffi

stream_ptr = ffi.new("struct ArrowArrayStream*")
libsqlite.sqlite3_arrow_export(stmt, 4096, 0, int(ffi.cast("uintptr_t", stream_ptr)))
reader = pa.RecordBatchReader._import_from_c(int(ffi.cast("uintptr_t", stream_ptr)))
table = reader.read_all()
assert len(table) == 10
```
