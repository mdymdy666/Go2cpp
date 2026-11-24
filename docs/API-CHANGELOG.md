# API 变更记录（API-CHANGELOG）

> 记录 `include/go2cpp/**`（公共头）与 `Go2Cpp-modules/base/*`（复用模块）的公开 API 变更。
> 冻结规则、统计口径与模块清单见 **`docs/reports/t3/api-surface-freeze.md`**。
> 版本遵循语义化版本：**major** = 删除/改名/语义变更；**minor** = 只增；**patch** = 无表面变化。

## 条目模板（复制后填写）

### vX.Y.Z — YYYY-MM-DD — <一句话标题>

- **类型**：新增 / 修改 / 废弃 / 删除（四选一）
- **模块**：`error` / `logging` / `math` / `hash` / `path` / `platform` / `concurrency` / `network` / ...
- **符号**：新增写新签名；删除/改名写旧签名并给出新签名
- **兼容性**：source / binary / behavioral（逐项说明破坏面；无破坏写「无」）
- **迁移**：旧 → 新 的最小替换示例（删除或改名时**必填**；新增可写「无需迁移」）
- **验证**：`api_surface_scan.py` 前后 diff 摘要 + 相关测试命令/结果

## 已发布

### v0.9.0-rc1 — 2026-11-24 — API **冻结候选（RC）**（尚未正式冻结）

- **类型**：冻结候选（基线记录；**验收完全通过后才升 v1.0.0**，此前 API 仍可调整但需记 CHANGELOG）
- **范围**：`include/go2cpp/**`（421 个公共头，433 个 `.hpp` 中排除 12 个内部头）+
  `Go2Cpp-modules/base/{encoding,error,hash,log,math,path,platform}`（44 个头、423 个符号）
- **基线**：**3978 个公开符号** —— 函数 1567 / 类与结构体 1167 / 常量 750 / 枚举 244 /
  别名 209 / 变量 41；HEAD `0ecc57e`，include 子树 `3e8cc01`
- **兼容性**：候选基线，**不构成兼容承诺**；正式冻结见未来的 v1.0.0 条目
- **豁免**：内部头（`detail/`、`*.inc`、`*_internal.hpp`、`*_detail.hpp`）与 6 个 `.h` 转发头不受冻结约束
- **验证**：`python3 scripts/api_surface_scan.py --root . --json /tmp/api_surface.json`
  （期望 `symbols_dedup=3978`；扫描器随提交 `dd41a7e` 入库）
