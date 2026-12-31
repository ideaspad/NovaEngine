# LBSHIP-02 多机日志与成本复核

依据 [ADR-0031](../../../../docs/adr/0031-ios-metal-baseline.md)、[交付矩阵](../../../../docs/architecture/target/platforms.md)、[N03 A4](../../../../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性) 和[性能预算](../../../../docs/engineering/PERFORMANCE_BUDGET.md)。[check_device_matrix.py](check_device_matrix.py) 在离线主机重新执行四包检查、日志回放与数据关联。输出恒为 `deviceExecution=not_run`、`releaseApproved=false`。即使输入含真机标识，离线检查也无法独立证明采集来源。

在仓库根使用 Python 3.11+。保留原始项目、kit、四个完整构建目录及独立交付的摘要。清单与实测输入放在单独的仓外目录。报告写到所有输入目录之外的新文件。签名改变包字节时须先按交付流程核准最终安装包及回执，不能沿用未签包摘要。

```powershell
python -B tests/library/platform/ios/test_device_matrix.py -v
python -B tests/library/platform/ios/check_device_matrix.py `
  --project $project --kit $kit $kitPin `
  --app $devNative $devNativePin --app $devManaged $devManagedPin `
  --app $shipNative $shipNativePin --app $shipManaged $shipManagedPin `
  --manifest $manifest $manifestPin --out $report
```

## 清单与测量文件

直连时在[采集命令](README.md)上同时传 `--device-out` 与 `--log-out`。用报告的 `deviceSha256` 与 `logSha256` 分别核对两份新文件，再把单台设备 JSON 路径及摘要填入 `device`。报告内的 `device` 摘要对象缺少原始 `hardwareProperties` 等分组，不能作为设备文件。签名分发渠道独立收集同格式的单台记录和日志。设备记录须包含系统构建号。元数据与 Metal 的系统补丁版本或已知 Apple GPU 家族不一致时，单机复核与矩阵都会拒绝。

以下为单行结构示意。尖括号处须填写真实标识和原始文件字节的小写 SHA-256。引用路径相对清单目录，使用正斜杠。禁止父目录、盘符、软链接及重解析点。每台设备每种包仅一行，不同设备不可复用相同日志。设备 JSON 使用 [run_device.py](run_device.py) 的单台物理设备元数据格式，日志保留两次启动和退出的完整输出。15、16 代使用 `signed_distribution`，17 以上可使用 `devicectl`。每个独立批次重新出清单。

```json
{
  "schema": "nova.platform.ios.device_inputs.v1",
  "runs": [{
    "udid": "<udid>", "receiptPin": "<receipt.json>", "channel": "signed_distribution",
    "device": {"path": "phone.json", "sha256": "<device>"},
    "log": {"path": "phone-dev-native.log", "sha256": "<log>"},
    "measurements": {"path": "phone-dev-native.json", "sha256": "<measurements>"}
  }]
}
```

测量文件由独立采集方填写。绑定设备元数据、包、回执和日志，禁止以同批其他运行的数据补空。下例数字仅说明单位和结构。

```json
{
  "schema": "nova.platform.ios.measurements.v1",
  "receiptPin": "<receipt.json>", "deviceSha256": "<device>",
  "packageSha256": "<installed package>", "logSha256": "<log>",
  "configuration": {
    "quality": "base", "cache": "warm", "workload": "outfit",
    "power": "battery", "seed": "1", "refreshHz": 60, "scaleMilli": 3000
  },
  "safeArea": [
    {"frame": 1, "targetGeneration": 1, "windowPx": [1179,2666], "insetsPx": [70,0,40,0], "drawablePx": [0,70,1179,2556]},
    {"frame": 3, "targetGeneration": 2, "windowPx": [2666,1179], "insetsPx": [0,70,0,40], "drawablePx": [70,0,2556,1179]}
  ],
  "metrics": {
    "coldStartNs": [140000000,156000000], "warmStartNs": [73000000],
    "downloadBytes": [123456], "peakMemoryBytes": [45000000],
    "cpuFrameNs": [{"frame": 3, "submission": 3, "ns": 5700000}],
    "gpuFrameNs": {"missingReason": "当前设备无可关联的 GPU 时间查询"}
  }
}
```

- `safeArea` 对应第一次启动的横屏和竖屏呈现帧，按帧号递增。统一为窗口坐标系左上原点的整数像素，依次填写窗口宽高、安全区上左下右边距、实际绘制区域的左上角坐标和宽高。`scaleMilli` 是显示缩放倍数乘以 1000。逐帧核对显示目标代数、绘制尺寸及安全区包含关系。保留原始视图测量及截图供复核。
- `metrics` 六项均须填写。CPU 和 GPU 采样各自用第一次启动中可关联的帧号和提交序号，禁止把两者相加或用 `elapsedNs` 推算。不能采集的指标或安全区改填含具体原因的 `{"missingReason":"…"}`。各指标保留各自样本数，按升序第 ⌈n×p⌉ 项报 P50、P95、P99 和最大值。
- `launchCounters` 按启动分列可观察到的最后一帧累计值。根据同源项目逐帧检查 8 次 SDK 调用、3 项传输和 24 字节复制，区分原生与托管分配和 GC。日志可能只含部分呈现帧，`observedElapsedNs` 仅统计可见记录的应用帧间隔。相同设备、包档、渠道、配置与首帧分辨率下才列托管减原生差值。
- 退出码 1 表示校验失败或输出不可用。退出码 2 会生成缺测报告，列明缺少的系统档及变体、设备类型、Apple3 与较新 GPU、直接调试记录、首次启动中五次后台恢复首触、测量缺口或不可比配置。退出码 0 仅表示这组离线检查齐备。单测使用模拟包和合成数据。
- 样本数、独立冷启动、缓存与下载条件、热稳定性、CPU/GPU 时钟域、实机签名与安装、真实故障、A4 其他场景及独立复核仍按原验收规程单独交证。脚本不会给出预算达标或设备签收结论。
