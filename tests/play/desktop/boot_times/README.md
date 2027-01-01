# PLROUND-03 Windows 独立进程冷启

每次测一款、一个档位和一个业务版本。使用[更新实测](../updated_routes/README.md)同一套公开清单、已封存的 A 和签发的 B。先核对来自制品负责人的 public.json 摘要。输出须为单独的新仓外目录，预留图像和本地数据空间。实测时需要独占当前 Windows 桌面，保持无人操作。

```powershell
$tool = 'tests/play/desktop/boot_times/run.py'
python -I -B -S -X utf8 $tool live --public $public --pin $publicPin --route fall_pack --version B --runs 1 --out $trial --exclusive-desktop
python -I -B -S -X utf8 $tool live --public $public --pin $publicPin --route fall_pack --version B --runs 20 --out $out --exclusive-desktop
python -I -B -S -X utf8 $tool replay --out $out --pin $reportPin
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/boot_times -p 'test_*.py'
```

- `fall_pack` 和 `port_pack` 用 Window，`fall_play` 和 `port_play` 用 PreviewWindow。按实际安装核对 profile、逻辑尺寸、模块、业务与零参数入口。两档均不接控制通道。回放使用 live 输出的 report.json 摘要，检查封存输入副本、目录文件清单、原始采集轨迹、原图、进程计数和统计，无须原安装。
- `A` 从新的隔离本地账户开始。`B` 先用公开工具投递，单独启动确认，保存选槽记录和首个可见状态。正式样本均要求同一已确认槽、generation 3、无待确认尝试、无恢复。每个样本前检查同类窗口已退出，等待本轮进程正常结束后再启动下一轮。
- 单轮供预检。完整组要求 20 次独立启动。遇到失败就停，留存失败位置和已有原件，回放失败组仍返回非零。换新目录复测，禁止用新成功样本替换原失败。分位数按最近秩计算，记录最慢轮次。工作集和提交量峰值为 Windows 进程生命周期计数，星潮涵盖第二波结束，不能解释为入战瞬间的内存或帧时间。

## 计时口径

从创建子进程调用前的单调时钟开始。`windowMs` 到首次发现可见窗口，`foregroundWaitMs` 从发现窗口到前台，`focusWaitMs` 从前台到焦点。保留系统的前台限制和等待，总时长不扣除这些区间。`processToHealthUtcMs` 单独按进程创建和健康回执确认 UTC 算，回执只能说明已提交。

`firstObservedMs` 到第一次在前台读取客户区原图，`firstCorrectMs` 到第一张通过原判据的完整机库或英文停机坪。继承窗口就绪、稳定等待及模块检查，`captureOverheadMs` 记录就绪后到首张图的开销。每次最多连续观察 20 张，留存每张原图和此前未匹配的原因。可见时间是观察上界，无法给出显示器硬件实际扫描时间。

`coldStartMs` 到首次输入后的第一张正确反馈，`inputToFeedbackMs` 从按下调用开始，`releaseToFeedbackMs` 从释放完成开始。星港按原左键切中文并复核三张标签、在地位置及无尾焰。星潮按原卡启动，先观察入战反馈，再按第 8 颗路线的原定时和允许偏差核对入战、前两次选道与穿越。进度条读数以秒记，不能替代内部逻辑步计数。后续验证不计入首次反馈。

这里使用本地已安装文件、独立进程及同组隔离账户。系统文件缓存及编译缓存状态未控制，不能外推到缓存已清空、首次下载或其它设备。20 次完成只表示该组测量齐备。
