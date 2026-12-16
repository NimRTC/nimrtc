# Slice: v1-4-3-vaapi-amf-fix

## Spec

**v1.4.3 规划 WP-0（`docs/plan/v1.4.3-plan.md` §2 WP-0）。**
补丁 `c0fcc8fe`（PR #241）已落地：VA-API 会话恢复后强制 IDR，AMF 无包
返回显式 `kErrTryAgain` 并计数，AMF 提交 FIFO 有界，发布预检锁定 tag 基线。
本片为追认片：产物已在分支上，补齐 zelto 证据链后合入 `main`。

来源：只读 `docs/plan/v1.4.3-plan.md` §2 WP-0。

## Summary

追认已落地的编解码器补丁，冻结规格，跑门禁，签字后合并。

## 目标

1. 规格冻结，写集与 `c0fcc8fe` 的 9 个文件一致。
2. 门禁绿：定向 `ctest -R "h265|amf|vaapi|engine"`。
3. 签字合并进 `main`（PR #241 关闭）。

## 与其它片的边界（本片**不做**）

- **不做** 任何新编解码器行为（硬件往返仍延期 X-9）。
- **不做** 范围外修复，评审中发现的问题另开提交。

> **只读清单**（分开成条）：
>
> - 只读 `docs/plan/v1.4.3-plan.md` —— 规划不改

## 范围

- `CHANGELOG.md`
- `docs/plan/release-status-v1.4.md`
- `scripts/check-release-freeze.sh`
- `src/engine/src/engine_video_streams.cpp`
- `src/engine/src/video_pipeline.cpp`
- `src/modules/h265/src/amf_h265_encoder.cpp`
- `src/modules/h265/src/vaapi_h265_encoder.cpp`
- `src/plugins/include/nimrtc/plugins/base.hpp`
- `src/plugins/include/nimrtc/plugins/video_codec.hpp`
- `tests/acceptance/v1-4-3-vaapi-amf-fix/**`

## 设计

产物已在 `fix/vaapi-idr-amf-tryagain` 且 PR #241 全部 CI 腿 SUCCESS，
故走 `zelto retro` 追认（ADR-148）：核实写集每条路径都在落点上，
不冒充门禁通过；随后照常 `gate` → `sign --approve` → `merge`。

## 验收标准

1. VA-API `recover_session()` 后置 `force_idr_next_` 且计数 `recoveries`。
   验证方式：验收脚本读源码断言。
2. AMF 无包返回 `kErrTryAgain`，引擎两条编码路径透传，`try_again` 计数。
   验证方式：验收脚本读源码断言。
3. `pending_infos_` 有界 `kMaxPendingInfos = 120`，非单调 PTS 被拒。
   验证方式：验收脚本读源码断言。
4. 发布预检打印 `git ls-remote --tags origin` 并同步 tag 基线。
   验证方式：验收脚本读 `scripts/check-release-freeze.sh` 断言。
5. 验收文件没有遗留 `test.todo`。
   验证方式：验收脚本读自身文件断言。

## Checklists

- [ ] 追认产物在落点上
- [ ] 门禁定向用例绿
- [ ] 签字并合并进 main

## 归属

**`v1.4.3` WP-0**（`docs/plan/v1.4.3-plan.md`）。
