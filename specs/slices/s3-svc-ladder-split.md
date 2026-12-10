# Slice: s3-svc-ladder-split

## Spec

**S3（1.4.x / v10）：层感知阶梯拆分——把 R5 的拆分规则用在一流内部的 encodings 在其为同一 SVC 流的空间层时，阶梯不得把层当作独立 encoding 双重计数；下限（floor）在带宽塌陷时仍然成立。一条规则、两个层级，写成文档。**

来源：只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` §2 S3、§4 S3 DoD、§3 writeset。

## Summary

**R5 拆分规则下沉到层内；层不双计、floor 不破；规则成文。**

## 背景

- R5 的拆分规则按 encoding 维度切码率；SVC 流里多个 encoding 等于同一流的空间层，若按独立 encoding 拆，会重复分配、floor 失真。
- S2 已把「哪些 encodings 属于同一 SVC 流」协商进配置面，本片消费该事实。

## 目标

1. 拆分时识别同流空间层，合并记账（码率在层间按既有比例拆，不新建第二套比例表）。
2. floor（保底码率）在塌陷场景下仍成立，有专门测试。
3. 规则写成文档（代码注释或 `docs/` 中一处），两层级口径一致。

## 边界（不做）

- 不改 R5 规则本体（encoding 级口径）；只扩展层级记账。
- 不做测量对比（S4）；不做 VP9 编码面（S1）、不做协商（S2）。
- 不引入新的 BWE 策略；只消费既有带宽估计结果。

## 范围

- `src/engine/include/nimrtc/engine/svc_config.hpp`、`src/engine/include/nimrtc/engine/engine.hpp`（仅必要字段）
- `src/engine/src/video_stream_set.hpp`
- `src/engine/src/bandwidth_allocation.hpp`（规则本体 **header-only**，无对应 .cpp；层感知扩展加在此头或其调用点，见设计节）
- `src/engine/src/transport_manager.cpp`（若需在调用点合并同流层——以实际改动面为准，不要预先扩面）
- `bandwidth_allocation` 旁的单元测试 + floor-塌陷测试（测试文件实际路径以现有测试布局为准）
- `CHANGELOG.md`
- 本规格文件

**只读、不改**：

- 只读 `docs/plan/v1.4x-svc-send-and-gm-interop-plan.md` —— 本片所属计划

> 与 S2 的关系：共写 `svc_config.hpp`/`engine.hpp`，必须在 S2 合入后开跑。

## 设计

- 层组标识来自 S2 的配置面（同流多层），拆分时先按流合并总码率，再按层内比例切分。
- floor 判定在合并后进行，保证「每层各自 floor」不再把总需求抬高到不可行。
- 文档：规则用一段注释说明「encoding ⊃ 流 ⊃ 层」两级口径与双重计数禁令。

## 验收标准

1. **不双计**：同流两层 encodings 的分配总和等于按单个流分配的结果（单元测试断言）。
2. **floor 成立**：带宽塌陷用例下每层仍获 floor 码率（专门测试）。
3. **回归**：非 SVC（simulcast/单层）分配结果与改动前一致（既有测试全绿）。
4. **成文**：规则注释/文档存在且与测试口径一致（review 项）。

## DoD

- 定向 `ctest -R bandwidth|ladder|svc` 全绿（按仓库代理约定只跑定向）。
- `CHANGELOG.md` 一条 additive 条目。

## Checklists

- [ ] 同流层合并记账
- [ ] floor 塌陷测试通过
- [ ] 规则成文
- [ ] simulcast/单层无回归

## 风险

- S2 的流标识若不稳定，本片无米下锅：依赖未合入不得开跑。
- 比例表复用错位会让单层结果漂移：以回归测试守住。

## 归属

`1.4.x` / M5。依赖：S2 已合入。下游：S4。
