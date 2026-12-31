# RFFLOW-01 双卡游戏接入约定

[任务](../../../specs/011-refactor/evidence/TASK-011-14.md) · [实例选择和修改](../../../specs/011-refactor/contracts/agent.md) · [源图显示边界](../../../specs/011-refactor/plan.md#14-包的源图显示边界)

## 主循环和采集

应用从 app 目录启动，路径均为绝对路径。游戏不改写工程。采集写入全新证据目录，隐藏独立窗口，固定 960×540。

```text
dotnet Counter.dll --play --input PROJECT
dotnet Counter.dll --capture --input PROJECT --out EVIDENCE
dotnet Counter.dll --capture --input DATA --out EVIDENCE --build-id ID --revision REV --content GPU --compatibility COMPAT --delivery PIN
```

源版采集用 UTF-8 单行 JSON 握手。RUN 每次发一行并 flush，等待回执后再改文件或发下一项。首条为 `{"name":"initial","action":"frame"}`。动作 `frame` 绘制当前视图，`reload` 在同一进程读取 Scene 根依赖闭包、复验并尝试更新右卡，`occlude` 实际遮住选点。下一帧恢复。每条命令的 name 唯一，使用小写英文字母、数字、短横线。输入 EOF 正常退出。包版自动采一帧 initial 后退出，不消费指令。

每帧先写 `<name>.rgba` 和 `<name>.json`，再向 stdout 输出 `{"name":"initial","file":"initial.json","sha256":"…"}`。摘要均为实际字节 SHA-256 小写十六进制。无其他 stdout 内容。退出 0 表示采集完成。源错误用原视图取图并附 fault。进程、展示、取图或协议异常写 stderr 后非零退出，保留原失败。

帧 JSON 使用 System.Text.Json 驼峰字段名、枚举名字符串、包含字段。顶层为 `schema=1, mode, session, pid, name, action, sequence, width, height, revision, reads, hashes, fault, game, view, receipt, file, sha256`。mode 为 source 或 pack，session 为进程新建 GUID 字符串，sequence 从 1 开始。源 revision 为当前有效 PreviewSnapshot.Digest，reads 为本次实际读取的路径数组，hashes 为当前快照相对路径到摘要的字典。包版 revision 为 ContentRevision，reads 为空数组，hashes 为空字典。fault 成功为 null，源拒绝为 `{code,file,path,offset}`。file 与 sha256 对应本帧原始图。提交、呈现与读回分别检查。

- game 为 `{world,scene,left,right,requests,grants,bursts}`，卡为 `{instance,componentInstance,placements,node,component,typeGuid,fieldId,field,opacity,layers}`。placements 为字符串数组，layers 为 SceneValue.Layers。另可有业务字段。
- view 为 `{version,submission,rows,origins,quads,glyphs,particles,bindings,pick,hits}`。前七项沿用 09 SDK 对象，quads 为实际提交数组。bindings 各项含 row、localId、button、instance、address。address 以 rootGuid、placements、node、component、typeGuid、stableId、field 定位。选点 (680,258) 的 pick 包括 x、y、occluded、address 及按最上层到最下层列出的 contributors。每项含 quad、row、alpha 和 contribution，被遮挡的层保留零贡献。hits 按 (680,258)、(224,262)、(704,262) 记录 x、y、input、row、action、localId。
- receipt 为 `{frame,device,epoch,completion,mount,texture,vendor,adapter,records,drawCalls,submitted,readback,presented,status,beginQpc,endQpc}`。开发端 mount 为 0，包端大于 0。

## 模块调用

所有 C# 文件用全局命名空间，net10.0、x64、nullable 和 AllowUnsafeBlocks。Counter.csproj 参数 `-p:NovaDir=搬迁后程序集目录 -p:NovaPackOnly=false|true`。只引用 Game.Types 和 Nova 的 Language、Scene、SceneAssets、Assets、Ui、Effects、Composition 八个 DLL。包版定义 `NOVA_PACK_ONLY`，不编入 PngSource、Play、Showcase、源读取与重载路径。项目原生展示端 NovaCounter.dll 在开发端使用 Nova::DirectPreview，在包端使用 Nova::Direct。

1. **入口**　Program 选择模式。源版无参数或 `--play [--input PROJECT] [--out NEW]` 调 `Play.Run(string project, string? output = null)`。默认工程为 app 的兄弟目录 project，指定输出才在隐藏窗口演练并保存 play.json。其余命令按上文运行。
2. **场景**　Program 以 `PreviewLoader.Prepare()` 得到 snapshot，后续 `Prepare(snapshot, "c300000000000021")`。以 `Cards.Catalog(snapshot.Read)` 取声明并传递 `() => loader.Verify(snapshot)`。包版从 `PackReader.Open(input, revision, buildId)` 依次 Decode 并 CheckGraph 两组 Startup、Complete 字节，调用 Verify，以 `Cards.Catalog(path => files[path])` 取完整声明。两版均用 `new Shop(AssetGraph graph, FieldCatalog catalog, Action verify)`。Shop 是 IDisposable，提供 World、Scene、Left、Right。开发重载同参 `Shop.Prepare` 返回候选，经 `Shop.Publish(candidate)` 复验后仅更新右侧投影，保留活局和左右实例。每帧以 `object Shop.Snapshot()` 取得 game。
3. **窗口与解码**　`new Display(bool visible, string? content = null, string? compatibility = null, string? delivery = null)` 实现 IDisposable。源版取 `PngSource.Capture(snapshot, 0xc300000000000012UL, 7UL)`，以 `display.Stage(source)` 暂存，首次成功呈现生效，失败时 `display.Discard()`。同一图片与切片不重复上传。包版只交付 content、compatibility、delivery。窗口以 `CounterInput Next()` 和仅隐藏模式的 `CounterInput Send(uint message, int x, int y)` 轮询本窗口消息。
4. **表现**　`new Panel()` 为 IDisposable。按帧调用 `Paint Panel.Prepare(AssetGraph graph, Shop shop, bool occlude = false)`、`Receipt Display.Draw(ReadOnlySpan<PaintQuad> commands, bool capture = true, bool shortReadback = false)`、`Panel.Present(Paint paint, bool presented)`、`object Panel.Snapshot(Paint paint)` 取得 view。commands 为 paint.Quads，原图取 `display.Pixels`。提交、显示、读回分开检查。02 补采保留 `Display.Redraw()`，不重新触发任何游戏动作。

## 数据、选择与回放

- RUN 分 `prepare --dotnet EXE --types FILE --vs-root VS --out BUILD`、`capture --build BUILD --pin SHA --out RECORD` 和 `verify --record RECORD --pin SHA --out CHECK`。SHA 依次取独立保存的 build.json 和 summary.json。准备函数传 Path，out 为新目录，返回可序列化字典。使用 `sdk.build(out,dotnet,types,ui=None)` 和 `native.build(out,vs_root,dxc=None,ui_root=None)`，分别在各自 out/{source,pack}/app 产出交付文件，RUN 按配置合并并拒绝覆盖。
- `project.prepare(out,types,build_id)` 创建 `out/{normal,reordered,broken,stale}/project`。正常和重排 A 去除右卡 overrides，重排交换 Scene 两个放置顺序。坏引用与失效覆盖分别保留。开发进程只带应用和工程，不带包、Builder 或导入缓存。对已核实的 B 调 `project.pack(out,source,build_id)`，沿用 09 的 `bundle/delivery`、`gpu` 和返回的 buildId、contentRevision、gpu.compatibility、gpu.delivery。交付仅运行应用和两份内容。
- 沿用 [09 布局](../effects/compose/README.md)。左上原点，RGBA8、黑色不透明清屏、按钮底色、汉字和单纹素红切片。右剑取图点 (680,258)，按钮另测 (224,262) 与 (704,262)。穿透图片的输入命中和实际绘制贡献分开。遮挡时须拒绝定位。选择 Scene c300000000000021 下放置链 17/4，左为 16/4，剑 c300000000000023 的节点 9、组件 11，Sprite d100000000000001 字段 2 为 opacity。UI c300000000000024 下同号按钮属于另一根，分别含图像 161、171。LocalId 保持字符串，不能依赖遍历顺序。
- EDIT 在 A 上按画面定位，仅向 assets/scene.json 的 localId 为 17 的放置点添加一条 `{"placements":["4"],"node":"9","component":"11","field":"opacity","value":0.5}`。隔离预览 B，验证读集和授权后只合入测试副本。原进程重载，再由新进程重读，左实例、模板和业务不变。过期或重复提案不得额外写入。遮挡、失效覆盖、坏引用分别保留失败、可用旧视图和恢复后成功证据。
- RUN 保存命令、依赖、进程输出、读写集与各次证据。TRACE 和 PIXEL 使用独立预期，从冻结档重算身份、来源、布局、覆盖、像素和包版行为。此阶段不派发领奖。后续 02 从相同入口重置并重放输入、事件、补采和到期。

## 冻结样本的次序

在 RECORD 的 normal 与 reordered 各自运行一个持续进程，evidence 记录下表八帧。reads 原样保存本次 Prepare 和 Verify 的读取轨迹，允许重复文件名。单纯重绘时不读工程，reads 为空。

| name | action | 验证内容 |
| --- | --- | --- |
| initial | frame | 首开 A，左右均为 1 |
| broken | reload | 右侧 prefab 指向不存在的 GUID。拒绝替换，仍能绘制 A |
| repaired | reload | 恢复原文件后重载 |
| stale | reload | 覆盖指向不存在的节点 99。拒绝替换，仍能绘制 A |
| restored | reload | 恢复原文件后重载 |
| occluded | occlude | 末尾加一条纯色矩形 (676,254,8,8)，RGBA 为 0x405878ff，row 为 4294967295。遮住选点，拒绝给出可写地址 |
| clear | frame | 取消遮挡，重新选点 |
| applied | reload | 仅在隔离预览成功和写入复核后，加载 B 的右侧 0.5 |

每组另在 preview、restart 用新进程分别读取候选与已写回的工程，各采 initial 一帧。normal 的 B 生成唯一一份交付，位于 RECORD/delivery。包版新进程的 initial 一帧位于 RECORD/pack。每个采集进程保留 commands.jsonl 和 process.json，区分动作提交与回执时间、进程、会话和退出状态。edit.json 记录实际选择、候选、复核、拒绝及单文件写入。

试玩另用 RECORD/play 与 RECORD/play-b 两个隐藏窗口进程，分别读取 normal 的 A 和 B。两者各向本窗口发 14 条相同的输入，保存 10 张真实读回图和 play.json。右侧大剑与宝石共同使用当前卡片的透明度，左卡和其他区域不得随该字段改变。这里的试玩对照用于确认改动在玩家界面可见。完整的请求、回执、重复事件和补采仍由后续 RFFLOW-02 单独判定。
