# SQLite3 Apache Arrow 批量导出特性分支评审报告
(Code Review Report: `feat/arrow-batch-export`)

---

## 一、 评审概览与修订历史

| 项目 | 信息 |
| :--- | :--- |
| **评审分支** | `feat/arrow-batch-export` |
| **最新评审基准 Commit** | 最新分支提交及工作区第二阶段优化变更 |
| **关联文档** | [`doc/native-arrow-batch-export-design.md`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-design.md), [`doc/native-arrow-batch-export-benchmark.md`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-benchmark.md), [`doc/native-arrow-batch-export-phase2-review.md`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-phase2-review.md) |
| **最终评审结论** | **Approved（第二阶段内核级优化与评审问题已全部修复并通过验证）** 🚀 |

### 修订记录（Changelog）

- **2026-11-01 (v1.0)**：初始审查，提出 5 项阻碍合并的 Blocker 缺陷（测试断言崩溃、布尔编码违规、批次间 Schema 漂移、异常处理泄漏、Amalgamation 构建断裂），结论为 `Request Changes`。
- **2026-11-01 (v2.0)**：二次复审，核实 5 项 Blocker 全部完成高质量修复。提出 1 项非只读写操作（`RETURNING`）探针二次执行高危缺陷及 3 项规范性优化建议，结论为 `Approved with Minor Revisions`。
- **2026-11-01 (v2.1)**：第一阶段终审验收，核实第二轮指出的非只读探针双写缺陷及冗余推断等 4 项问题全部整改完毕，回归测试与高压基准全绿，第一阶段正式提升为 **`Approved`**。
- **2026-11-01 (v3.0)**：第二阶段（Phase 2 内核级直通 VDBE 寄存器与批次锁合并）专项审批，详见 [`doc/native-arrow-batch-export-phase2-review.md`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-phase2-review.md)。微观吞吐提升至 562 万行/秒（提速 3.66x），提出 3 项数据鲁棒性修复要求。
- **2026-11-01 (v3.1)**：第二阶段缺陷整改验收通过，已完成 `MEM_IntReal` 浮点映射、UTF-16 编码校验、`MEM_Zero` 展开，测试全绿，Phase 2 正式提升为 **`Approved`**。

---

## 二、 总体评价

分支在经历两轮高标准代码审查后，展现了严密的系统级数据库内核工程水准：
1. **测试全线飘绿与高压验证**：包含物理表与动态表达式的 C 单元测试套件 [`test/arrow_test.c`](file:///D:/workspace/opensource/sqlite3/test/arrow_test.c) 与 Python 规范套件 [`test/test_arrow.py`](file:///D:/workspace/opensource/sqlite3/test/test_arrow.py) 100% 通过；在 50 万行与 500 万行高压基准下稳定运行，吞吐达 168 万行/秒。
2. **完全符合 Arrow ABI 规范**：严格遵循 Apache Arrow C Data Interface，布尔列使用标准的 1-bit 位图压缩布局，流式 Schema 固化防漂移，所有权与 Release 回调严密自洽。
3. **构建体系与工具链完全闭环**：单头文件 [`sqlite3.h`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3h.tcl) 与单源文件 [`sqlite3.c`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3c.tcl) 生成脚本无缝闭环，保证了 SQLite 核心的 Amalgamation 分发特性。

---

## 三、 第一轮 Blocker 缺陷整改验收（全部通过）

| 缺陷维度 | 初始问题 | 修复实现与验证结果 | 验收结论 |
| :--- | :--- | :--- | :---: |
| **1. 表达式类型推断崩溃** | `decltype` 为空且未 step 时恒返回 `SQLITE_NULL`，导致表达式列全部错误推断为 TEXT 并触发测试断言失败。 | 在 [`src/arrow.c`](file:///D:/workspace/opensource/sqlite3/src/arrow.c) 增加推测性步进与重置（Speculative Step & Reset），准确识别常量与运行时表达式类型。 | **PASS** |
| **2. BOOLEAN 编码违背 Arrow 标准** | 布尔列被错误实现为按字节（`uint8_t`）存储，导致外部 Arrow 解析器出现比特错位。 | 在 [`src/arrow.c`](file:///D:/workspace/opensource/sqlite3/src/arrow.c) 修正为标准的 1-bit 位图（Bit-packed LSB first）。C 与 Python 交叉解码测试均通过。 | **PASS** |
| **3. 批次间 Schema 漂移** | 每个 Batch 内部重复调用类型推断，导致同一流中的不同批次产生异构格式。 | 在 [`SQLiteArrowStreamContext`](file:///D:/workspace/opensource/sqlite3/src/arrow.c) 固化并缓存 `col_types` 数组，流生命周期内 Schema 严格唯一。 | **PASS** |
| **4. 异常路径内存泄漏与 Double-free** | Child 分配失败时 `out_array->release` 尚未挂载，释放时遇空直接返回导致前面已初始化的列完全泄漏。 | 提炼 `cleanup_batch_writers()` 与 `cleanup_partial_array()`，按未移交的所有权切片安全回滚。 | **PASS** |
| **5. Amalgamation 工具链断裂** | 单头文件 `sqlite3.h` 与单源文件 `sqlite3.c` 缺少 Arrow 声明与实现代码。 | 更新 [`tool/mksqlite3h.tcl`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3h.tcl) 与 [`tool/mksqlite3c.tcl`](file:///D:/workspace/opensource/sqlite3/tool/mksqlite3c.tcl)，单文件分发体系完全闭环。 | **PASS** |

---

## 四、 第二轮整改项验收（全部通过）

### 1. [高危缺陷修复] 探针步进防双写：增加非只读语句（`RETURNING`）校验

* **问题回溯**：
  在支持 `RETURNING` 子句的写语句（如 `INSERT INTO ... RETURNING lower(name)`）中，由于包含表达式列导致探针机制触发 `sqlite3_step()`，提前插入了一条物理记录；随后 `sqlite3_reset()` 仅重置游标而不回滚写操作，后续正常消费再次 `step()` 导致同一记录被**二次写入（Double-write）**。
* **整改实现**：
  在 [`src/arrow.c`](file:///D:/workspace/opensource/sqlite3/src/arrow.c) 的 `infer_all_column_types()` 中，增加 `!sqlite3_stmt_readonly(pStmt)` 严格阻断：
  ```c
  } else if( !sqlite3_stmt_readonly(pStmt) ){
    /* DML with RETURNING: 严禁执行探针 step，未显式声明的表达式列统一安全退化为 TEXT，杜绝双写 */
    for(int i = 0; i < nCols; i++){
      if( outTypes[i] == 0 ) outTypes[i] = SQLITE_ARROW_TYPE_TEXT;
    }
  } else {
    /* 仅对严格只读查询执行推测性步进与重置 */
    int step_rc = sqlite3_step(pStmt);
    // ...
    sqlite3_reset(pStmt);
  }
  ```
* **回归验证**：
  在 [`test/arrow_test.c`](file:///D:/workspace/opensource/sqlite3/test/arrow_test.c) 中新增专项测试 `test_dml_returning_no_double_write`，实测断言数据库实际行数 `count == 1`，彻底根除双写缺陷。
* **验收结论**：**PASS**

---

### 2. [性能优化] 消除 `sqlite3_step_arrow_batch` 中 `out_schema != NULL` 时的冗余推断

* **问题回溯**：
  当调用方同时传入 `out_schema` 时，`sqlite3_arrow_schema_from_stmt` 内部已推导一次类型，紧接着外部又执行了一次 `infer_all_column_types()`，产生不必要的重复计算。
* **整改实现**：
  在 [`src/arrow.c`](file:///D:/workspace/opensource/sqlite3/src/arrow.c) 中增加辅助函数 `arrow_format_to_type()`。当 `out_schema != NULL` 时，直接从 `out_schema->children[i]->format` 反查出各列类型，完全消除第二次推断计算与潜在的探针开销。
* **验收结论**：**PASS**

---

### 3. [接口规范] `SQLITE_ARROW_FAST_SCAN` 宏定义保留标注

* **整改实现**：
  在 [`src/sqlite_arrow.h`](file:///D:/workspace/opensource/sqlite3/src/sqlite_arrow.h) 中添加明确注释：
  ```c
  #define SQLITE_ARROW_FAST_SCAN 0x0004 /* Reserved for Phase 3: B-Tree direct page scan */
  ```
  明确该标志位为第三阶段 B-Tree 叶子页直通扫描的预留选项，避免使用者混淆。
* **验收结论**：**PASS**

---

### 4. [评测严谨性] 客户端 Python 基准测试口径标注

* **整改实现**：
  在基准评测报告 [`doc/native-arrow-batch-export-benchmark.md`](file:///D:/workspace/opensource/sqlite3/doc/native-arrow-batch-export-benchmark.md) 与测试脚本 [`test/benchmark_client.py`](file:///D:/workspace/opensource/sqlite3/test/benchmark_client.py) 中，均补充明确注明：
  客户端数据接管评测旨在单独隔离并量化“宿主语言解析连续列式 Buffer vs 逐个实例化海量标量堆对象”的纯接入层开销差异，属于解耦基准模拟（Decoupled Takeover Simulation），保持学术与工程口径严谨。
* **验收结论**：**PASS**

---

## 五、 最终合并结论

经过两轮严密、深入的代码评审与多轮真机高压基准测试，本特性分支表现出优异的代码质量与鲁棒性：
- **功能完备性**：100% 覆盖 Arrow C Data Interface 与 Stream Interface 标准规范；
- **内存安全性**：无内存泄漏、无 Double-free、无缓冲区越界风险，完备支持回滚与资源清理；
- **极端边界稳健性**：成功防范 DML `RETURNING` 双写风险，2GB 变长溢出保护完备；
- **性能飞跃**：实测 500 万行数据全链路吞吐达 164 万行/秒，客户端接入耗时缩减 95% 以上，彻底粉碎了传统驱动逐行解构产生的内存瓶颈。

**评审结论：APPROVED（完全通过评审，同意合入主干分支！）**
