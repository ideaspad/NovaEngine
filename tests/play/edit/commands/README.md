# PLEDIT-01 与 02　离线工程编辑命令

[编辑验收](../../../../specs/012-game/contracts/edit.md) · [命令入口](../../../../tools/asset_baker/nova_edit.py) · [跨进程测试](run.py)

使用 Python 3.11+，在 Windows 本地 NTFS 上准备一份独立工程副本。工程根包含 `nova.project.json`、身份账和已绑定的类型声明。卷须支持逐文件 USN 与事务重命名。把请求文件、输出和备份放在工程外。命令只检查和修改已声明的源，运行时使用者标记为未知，不触发构建、游戏重开或输入派发。

## 查询与审批

在仓库根执行下列 PowerShell 命令，其中 `$project` 指向仓外工程，`$request` 指向一份 UTF-8 JSON 请求。安装版可将 `$entry` 换为安装根的 `nova_edit.py`，并在命令动词前加 `--install-pin $pin`。每次调用使用一个工程，`--request -` 可从标准输入读取请求。

```powershell
$entry = 'tools/asset_baker/nova_edit.py'
$index = python -I -B -S -X utf8 $entry inspect --project $project | ConvertFrom-Json
if (-not $index.ok) { throw $index.error.message }
$review = python -I -B -S -X utf8 $entry plan --project $project --if-snapshot $index.snapshot --request $request | ConvertFrom-Json
if (-not $review.ok) { throw $review.error.message }
$review.plan | ConvertTo-Json -Depth 20
```

`plan` 和 `dry-run` 都只预演。检查 `revision`、`writeSet` 和 `changes`，后者记录工程相对路径及原 UTF-8 字节区间 `[start,end)` 与 `replacement`。字段预演含 `before`、`after` 的地址、原文、运行值、覆盖与静态引用。身份变化见 `identity`，删除后重放置见 `remap`。保留 `$review.undo`，即使提交回读中断也能独立查询操作号。

经授权后，把明确批准的 `plan.digest` 交给 `$approved`。确认绑定工程版本、操作、完整请求字节和写集。请求排版变动也须重新审批。提交前会重新计算并核对。

```powershell
$result = python -I -B -S -X utf8 $entry commit --project $project --request $request --approve $approved | ConvertFrom-Json
if (-not $result.ok) { throw $result.error.message }
$result.snapshot
```

成功退出 0 并返回 `ok=true`。失败退出 2，查看 `error.code`、`message` 及可用的定位字段。提交结果不确定时用 `inspect` 和 `{"op":"status","operation":"已批准的摘要"}` 查询，只对明确的 `not_committed` 用原请求和 `--retry-of $approved` 重新预演。另行审批该次新摘要后，提交仍带同一个 `--retry-of`。遇到 `unknown` 或记录缺失先核实现场，禁止自动重发。

## 请求约定

无请求的 `inspect` 返回资产、类型、声明、放置身份与读集。下表的值来自测试所建的独立小工程，接入时从目标工程查询。身份号始终用字符串，重排传完整的同级顺序。

| 操作 | JSON 请求或附加字段 |
| --- | --- |
| 新增放置 | `{"op":"add","scene":"a701000000000001","prefab":"marker"}`。可指定 `parentId` 与未用的 `localId` |
| 重排同级 | `{"op":"reorder","scene":"a701000000000001","order":["12","10","11"]}`。可指定 `parentId` |
| 删除叶放置 | `{"op":"remove","scene":"a701000000000001","localId":"12"}` |
| 字段查询 | `op=inspect`，带下例的 `address`。读取 `source.authoredText` 与 `source.override.supplied` 核对原值和覆盖 |
| 写覆盖 | `op=set`，带 `address`、`expected`、`value`，数值原文直接进入候选 |
| 恢复继承 | `op=restore`，带 `address`、`expected`，去掉 `value`。仅删除本层对应的覆盖 |
| 按状态编辑 | 将 `address` 换为下例的 `binding` 和整数 `state`。共享来源先单独审批 `op=split` 和 `expected`，再查询、审批 `set` 或 `restore` |
| 撤销 | 保存预演或提交结果中的 `undo` 对象为新请求，再次预演与审批。回执须完整，工程版本须与原提交结果一致，原文字节须与记录相符。已退役身份永久保留 |

新增第三个放置后，按源地址单独改值。

```json
{
  "op": "set",
  "address": {
    "rootGuid": "a701000000000001", "placements": ["12"],
    "node": "3", "component": "4", "typeGuid": "b701000000000001",
    "field": "size", "stableId": "1"
  },
  "expected": {"effective": 24, "overrideExists": false},
  "value": 48
}
```

在另一份初始工程副本查询状态 1 使用的来源。这里状态 0 是共享回退状态，状态的业务含义由游戏定义。

```json
{
  "op": "inspect",
  "state": 1,
  "binding": {
    "scene": "a701000000000001", "prefab": "marker", "prefab_guid": "a701000000000002",
    "node": "3", "component": "4", "type_guid": "b701000000000001",
    "selector": "variant", "selector_id": "2", "fallback": 0,
    "field": "size", "field_id": "1"
  }
}
```

## 独立回归

将 `TEMP`、`TMP` 和 `TMPDIR` 指向已分配的仓外 NTFS 目录。脚本自行建立临时工程，逐次启动新进程，验证每个写集、拒绝结果、重读与撤销。第二行用于复验已安装工具，`$installed` 是入口脚本路径。

```powershell
python -I -B -S -X utf8 tests/play/edit/commands/run.py
python -I -B -S -X utf8 tests/play/edit/commands/run.py --cli $installed --install-pin $pin
```
