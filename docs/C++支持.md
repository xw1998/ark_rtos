# C++ 支持

**[简体中文](C++支持.md) | English([C++支持.en.md](C++支持.en.md))**

## 一句话

这块内核能跑 C++，但**能跑到哪一步是有确切边界的**：虚函数、函数内静态对象、
`new`/`delete`、全局构造与析构、纯虚调用即停机——都有；异常、RTTI、`libstdc++`
容器与算法——没有，且不是"还没做"，是这套目标上不该做（没有 libstdc++、没有
`.eh_frame` 解栈表、没有给它留的 RAM）。

开关 `ARKRTOS_USE_CPP`（默认 **0**）。关档 `arkrtos_cpp.c` 编成空 TU，
`nm` 里零已定义全局符号，镜像与行为逐字节不变。

## 一、三类边界，别混在一起谈

「C++ 不能用」这句话在历史上由三件互不相干的事组成。它们的解决方案完全不同，
混在一起谈就会得出「再写一个 init 函数就好了」这种错结论。

| 类别 | 内容 | 归属 | 有无开关 |
|---|---|---|---|
| ① 头文件 | 公共头必须带 `extern "C"` 包裹，否则同一个函数在 C++ TU 里是 C++ linkage、在 C TU 里是 C linkage，链接期报 `conflicting declaration with 'C' linkage` | 每个公共头（`kernelsrc/include/*.h`，共 89 个） | **没有开关**。`__cplusplus` 在 C 编译器里根本不存在，包裹对 C 构建逐字节无影响 |
| ② 运行期符号 | 编译器会生成对 C++ 运行期的调用（`__cxa_*`、`operator new`），目标上没有 libstdc++ 供它链接 | `kernelsrc/src/arkrtos_cpp.c`（本模块） | `ARKRTOS_USE_CPP` |
| ③ 全局构造器 | `.init_array` 谁来遍历 | **不是本模块**：链接脚本 + 启动代码（见 §5） | 各 port 自己 |

历史坑（2026-11-28 实测）：`arkrtos_event_set_from_isr` 在 `arkrtos_event.h` 与聚合
头 `arkrtos.h` 里各有一份声明，包裹加得不一致时 C++ 侧直接报
`conflicting declaration`。**这就是「全头 C++ 语法探针」必须存在的原因**——
它一次把 89 个头都编一遍，漏一个当场炸，而不是等到某天有人第一次
`#include <arkrtos.h>` 才发现。

## 二、怎么用

```bash
# 1) 打开开关（Kconfig 是唯一推荐路径）
#    config/arkrtos_defconfig:
#      ARKRTOS_USE_CPP=y
#      ARKRTOS_CPP_HEAP_BYTES=8192     # 0 = 不提供 C++ 堆（new 会停机）
#      ARKRTOS_CPP_ATEXIT_MAX=16       # 0 = 不提供 atexit 表
py -3 tools/kconfig/genconfig.py --kconfig Kconfig \
    --defconfig config/arkrtos_defconfig \
    --out kernelsrc/include/arkrtos_autoconf.h

# 2) QEMU 演示工程
make -f example/qemu_loongarch64/Makefile USE_CPP=1 CPP_HEAP=4096 CPP_ATEXITMAX=8
```

三个开关：

| 开关 | 默认 | 含义 |
|---|---|---|
| `ARKRTOS_USE_CPP` | 0 | 总开关。关 = `arkrtos_cpp.c` 空 TU、零符号 |
| `ARKRTOS_CPP_HEAP_BYTES` | 0 | 静态 arena 字节数（0..1048576，8 字节对齐取整）。**0 = 明确不提供 C++ 堆**：`operator new` 与 `arkrtos_cpp_malloc` 都不存在，`new` 是编译/链接期缺失，不是运行期返回空 |
| `ARKRTOS_CPP_ATEXIT_MAX` | 16 | 析构登记表的条数（0..256）。0 = 没有表，`__cxa_atexit` 返回 `ERR_OFF`，带析构的全局对象**不会**被登记 |

`CPP_HEAP` 与 `CPP_ATEXIT_MAX` 都**不**改变开关语义以外的行为：默认档下两者
都是"不存在"，不是"存在但很小"。

## 三、运行期符号表

每个符号一行：它为什么存在、失败时怎么办。

| 符号 | 做什么 | 失败语义 |
|---|---|---|
| `__cxa_pure_virtual` | 纯虚函数被调用 | 记 `ARKRTOS_FAULT_CPPFAIL`(14) + 打一行日志 + **关中断停机**。不"返回后继续执行"——那是让一个已经证伪的状态继续跑 |
| `__cxa_atexit(fn, arg, dso)` | 登记析构 | 满 → `ERR_FULL`（`ATEIOT_MAX=0` 时 `ERR_OFF`），**不覆盖、不丢弃**：丢一条析构等于让一个资源永远不被释放 |
| `__cxa_finalize(dso)` | 跑掉某个 dso 的登记 | `dso` 为 0 或 `&__dso_handle` 才跑（本模块只有一个 dso） |
| `__dso_handle` | 静态对象归属标记 | 指向自身，非 0 |
| `__cxa_guard_acquire(guard)` | 函数内静态对象首次构造保护 | 0→1 返回 1（由你构造），已是 1 返回 0；空 guard 指针 = `CPPFAIL` 停机 |
| `__cxa_guard_release` / `__cxa_guard_abort` | 构造完成 / 构造失败 | 写 1 / 写 0 |
| `operator new` / `new[]` | 静态 arena 分配 | 放不下 = `CPPFAIL` 停机（`-fno-exceptions` 下返回空等于让调用者解引用空指针）。要"失败可判"就调 `arkrtos_cpp_malloc()` |
| `operator delete` / `delete[]` / sized delete | 归还 | 块头 magic 不对（重复 free / 别人的指针）= `CPPFAIL` 停机 |

对面还有一份**给应用用**的 API（`kernelsrc/include/arkrtos_cpp.h`）：
`arkrtos_cpp_malloc` / `arkrtos_cpp_free` / `arkrtos_cpp_heap_info` /
`arkrtos_cpp_heap_used` / `arkrtos_cpp_atexit` / `arkrtos_cpp_run_atexit` /
`arkrtos_cpp_atexit_pending`。它们返回码可判（`OK / ERR_PARAM / ERR_OFF /
ERR_NOMEM / ERR_FULL`），**不会停机**——停机语义只属于编译器生成的调用那些
路径：那些地方调用方没有"检查返回值"的位置。

## 四、静态 arena 堆

为什么是静态 arena 而不是把内核内存池接上去：`operator new` 要在任何任务
上下文里、在任何初始化顺序下都能用，而内核堆的可用性有前置条件。静态 arena
永远是"就在那里"的。

* 布局：`{uint32 size; uint32 magic;}` 8 字节块头 + 8 字节对齐的负载，
  首块压在 arena 开头。`ARKRTOS_CPP_HEAP_BYTES=4096` ⇒ `total=4096`、
  首个空闲块 `maxfree=4088`。
* 算法：首次适配；余量够 `块头 + 最小负载(8)` 才切分（切一个"头比身子大"的
  碎块只会让下次更慢）；`free` 时从头到尾就地合并相邻空闲块。
* 惰性初始化：`g_cpp_heap_ready` + 首次使用时在临界区里建首块。
  **不能靠全局构造器**——"构造器有没有跑"正是本模块要解决的问题之一。
* 失败语义见上表；`arkrtos_cpp_heap_info()` 给 `total / used / max_free`
  三个读数，`used` 只算已分配块负载（不含块头），`max_free` 是最大单块空闲。

边界：单核、关中断实现（不是 CAS）。`free`/`malloc` 的互斥靠临界区，
`CPP_HEAP_BYTES` 很大时临界区会变长——这是取舍，写在这里而不是让人自己撞。

## 五、全局构造器：各 port 的契约（**不在本模块**）

没有 `arkrtos_cpp_init()`。构造器的遍历是"链接脚本 + 启动代码"的职责，做成
库函数只会多一条会忘的调用——忘了它，症状是"全局对象全是零"，而那种错误在
任何日志里都不会提自己一句。

| port | 现状 | 说明 |
|---|---|---|
| LoongArch64（`example/qemu_loongarch64/start.S`） | **已接** | 清 `.bss` 之后、`main` 之前遍历 `__init_array_start..__init_array_end`；空槽（0）与老式 `.ctors` 的 `-1` 结束标记都收；游标用 `$s0/$s1`（被调用者保存寄存器） |
| ARM（armcc / armclang） | **已接** | C 库初始化 `__main` 做同一件事，走 `.init_array` |
| RISC-V 32（`example/qemu_riscv32`） | **已接** | `example/qemu_riscv32/link.ld.in` 第 34-40 行已给 `__init_array_start/end` 并 `KEEP(*(.ctors))` / `KEEP(*(.init_array))`；`example/qemu_riscv32/start.S` 第 52-68 行在清 `.bss` 之后遍历这段区间（跳过 0 与 `-1` 终止符）。U-52 用 RV32 的 `[cpp] ctor-runs=1` 读数实测确认 |

验收判据不看"文档说接了"，看读数：两个 QEMU 目标上的演示都是
`[cpp] ctor-runs=1 tag=0x55aa0001` ——非 1 就说明构造器没跑或跑了两次。

## 六、`operator new` 的两条落法：asm 标签与修饰名标识符

C++ 编译器调用的是**修饰名**：LP64 下 `operator new(size_t)` = `_Znwm`，
`new[]` = `_Znam`，`delete(void*)` = `_ZdlPv`。本仓库所有构建清单都是显式
文件列表，新增 `.cpp` 要给每一套构建都加一行，所以这一组用 C 函数实现，
"符号叫什么"按编译器能力二选一：

* **GCC / clang（LA64 / RV32 / 宿主 / armclang）**：支持 `__asm__` 标签，于是
  `void *cpp_op_new(...) __asm__("_Znwm")` 一个 `.c` 就够（本仓库 LA64 / RV32 /
  宿主 GCC 均实测）。
* **armcc5 / IAR**：没有 `__asm__` 标签，但 C 标识符允许前导下划线与大小写
  混合——`_Znwj` 本身就是合法标识符。于是直接把函数**定义成** `_Znwj` 这样的
  名字，编出来的外部符号与 asm 标签那条路**逐字节相同**。这不是"支持不了所以
  缺席"，是同一条 ABI 换一种写法（`cpp_gate.py` 的 `symbols-armcc5` 判据用
  `fromelf -s` 逐个钉住六个名字，且关档零导出）。
* 两条路径共用同一份 `cpp_heap_alloc()`，包装层只负责符号名，语义没有分叉；
  `new` 失败一律走 `cpp_fatal()` 停机。
* 修饰名与指针宽度绑定：LP64 是 `_Znwm` / `_ZdlPvm`，ILP32 是 `_Znwj` /
  `_ZdlPvj`（`j` = `unsigned int` 的 `size_t`，**带尺寸的 delete 结尾也是 `j`
  不是 `m`**）。实现里两组都写了，用 `sizeof` 选，不假设"一定是 LP64"。
  这条不是推的：U-52 第一次为 RV32 构建时，链接器报
  `undefined reference to 'operator delete(void*, unsigned int)'`，
  查出来是本模块与宿主用例都把 ILP32 的带尺寸 delete 写成了 `_ZdlPvm`；
  两边错得一样，所以在 32 位宿主上一路自洽、只有真编 ILP32 交叉目标才暴露。
  现在 `cpp_gate.py` 的 `symbols-rv32` 判据把"ILP32 名字齐、LP64 名字一个都
  不许有"钉住了。

> 仍未验的是**真板上的十行读数**（本机只有 QEMU 与 armcc5 的编译/符号读数），
> 见 [真机验收清单](真机验收清单.md) R-17。

## 七、不提供的东西（明确取舍，不是遗漏）

| 项 | 原因 |
|---|---|
| 异常（`throw` / `try` / `catch`，`-fno-exceptions`） | 需要 `.eh_frame`/`.gcc_except_table` 解栈与 `libgcc` 的 unwinder，还要给每个栈加"能不能接住"的信息。RAM 与代码都付不起，且"异常穿过 RTOS 任务边界"本身没有语义（栈是切换的） |
| RTTI（`dynamic_cast` / `typeid`，`-fno-rtti`） | 需要每个多态类带 `type_info` 与 `__cxa_*` 类型系统 |
| `std::nothrow` / 不抛异常的 `new` | `nothrow` 是 libstdc++ 的常量与重载；`-fno-exceptions` 下要求"失败返回空"的调用方应该自己用 `arkrtos_cpp_malloc()` |
| `libstdc++` 容器 / 算法 / iostream | 没有 libstdc++。要 STL 就得把它 vendored 进来并确认它不依赖上面两条——那是另一个工程 |
| 多核上函数内静态对象的并发首次构造 | `__cxa_guard_*` 是 0/1 两态 + 关中断，不是原子 CAS。单核互斥成立；多核并发首次构造同一函数内静态对象**不在保证范围**（备选的"自旋等待"被否：可能在调度器起来前空转） |

## 八、证据

### QEMU LoongArch64（`make -f example/qemu_loongarch64/Makefile USE_CPP=1`）

```
[cpp] ctor-runs=1 tag=0x55aa0001
[cpp] vcall area=42 kind=7
[cpp] guarded area=2 calls=2
[cpp] heap rc=1 total=4096 used=0 maxfree=4088
[cpp] new ok=1 area=42 used=24
[cpp] delete used=0 maxfree=4088
[cpp] newarr sum=46
[cpp] atexit pending=2
[cpp] atexit ran=2 pending=0 dtor-runs=1
[cpp] done
```

十行分别对应：① 全局构造器在 `main` 之前跑过；② 通过基类指针的虚调用；
③ 函数内静态对象（本档特意**不**加 `-fno-threadsafe-statics`，让
`__cxa_guard_acquire/release` 真的被调用）；④ arena 初值；⑤ `new` 之后
`used=24`（`Rect` 是 16 字节负载 + 8 字节块头）；⑥ `delete` 后合并回整块；
⑦ `new[]`/`delete[]`；⑧ 构造期登记了两条析构（全局对象 + 函数内静态对象）；
⑨ 逆序跑掉两条、表清空、全局析构执行一次；⑩ 走到结尾（没中途停机）。

### QEMU RISC-V 32（`make -f example/qemu_riscv32/Makefile USE_CPP=1`）

同一份 `example/cpp_demo/cpp_demo.cpp`（U-52 起由两个架构共用），十行读数与
上面 LA64 **逐字节相同**：

```
[cpp] ctor-runs=1 tag=0x55aa0001
[cpp] vcall area=42 kind=7
[cpp] guarded area=2 calls=2
[cpp] heap rc=1 total=4096 used=0 maxfree=4088
[cpp] new ok=1 area=42 used=24
[cpp] delete used=0 maxfree=4088
[cpp] newarr sum=46
[cpp] atexit pending=2
[cpp] atexit ran=2 pending=0 dtor-runs=1
[cpp] done
```

这一档的价值不在"多跑一个目标"，而在把 ILP32 的修饰名真编出来过一遍：`nm`
能看到 `_Znwj` / `_Znaj` / `_ZdlPvj`，且 `_Znwm` / `_ZdlPvm` 一个都没有。

### 宿主用例（两档）

`kernelsrc/tests/test_cpp_host.c`：堆 512 / atexit 4 档 **89 checks**，堆 0 /
atexit 0 档 **18 checks**，`-Wall -Wextra -Werror` 零告警。失败路径（new 耗尽、
双重 free、把别人的指针交给 delete、纯虚调用、guard 空指针）在宿主上通过
`EXPECT_PANIC` 把停机接成断言——那些路径在板上只能停机，跑不了断言。

### 门禁

`tools/cpp_gate.py`（已接进 `tools/ci_gate.py` 的 `cpp` 项，远程档按
`LOCAL_TOOLCHAIN` 跳过）：

| 判据 | 内容 |
|---|---|
| `switch-default` | 三个开关默认值 + Kconfig + defconfig + autoconf 四处一致 |
| `symbols-off` | 关档 LA64 编译，`nm` 零已定义全局符号 |
| `symbols-on` | 开档 13 个 ABI 名字逐个查在 |
| `headers-cxx` | 91 个公共头合成一个 TU，g++（`-std=c++14`）与 gcc（`-std=gnu11`）各编一遍 |
| `host-cases` | 宿主两档用例 |
| `abi-guard` | `operator new` 一组两条落法都在（GNU/clang 用 asm 标签、armcc5/IAR 用修饰名标识符）；new 失败与纯虚调用走 `cpp_fatal` |
| `symbols-rv32` | ILP32 档编译，`nm` 里 `_Znwj` / `_ZdlPvj` 等齐全，LP64 名（`_Znwm` / `_ZdlPvm`）一个都没有 |
| `symbols-armcc5` | armcc5(Cortex-M4) 编 `arkrtos_cpp.c`，`fromelf -s` 六个 ILP32 修饰名全在、LP64 名不在；关档零导出。缺 armcc5 是 FAIL 不是 SKIP |
| `default-build` / `cpp-build` | QEMU(la64) 实跑：默认档 0 条 `[cpp]`；开档十行读数**逐项等于预期值** |
| `rv32-default` / `rv32-cpp` | QEMU(rv32) 同上：默认档 0 条 `[cpp]`，开档十行读数与 LA64 逐字节相同 |
| `parser-selfcheck` | 好日志判绿；缺行 / 读数错 / atexit 表没清 / 关档混进 `[cpp]` 四种坏法全判红 |

## 九、已知限制（摘要）

见 [已知限制](已知限制.md) 第二节。要点：单核语义、无异常/无 RTTI/无 libstdc++、
guard 的多核并发首次构造不保证、真机未验（本机只有 QEMU 与 armcc5 的
编译/符号读数）、`CPP_HEAP_BYTES` 里的临界区随大小变长。
