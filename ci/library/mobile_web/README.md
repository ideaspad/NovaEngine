# 移动浏览器同包集成作业（LBSHIP-05）

对应 [LBSHIP-05](../../../specs/010-library/work.md)。前置为 `LBPORT-02`（07 移动浏览器样本）与 `LBSHIP-03`（桌面 Web 冻结制品）。本作业严禁重编或替换站点文件，必须绑定 `LBSHIP-03` 签收的同一份 `matrix.json` 与四组 Web 制品。

## 离线预检

无需真机即可在项目根验证校验器、负例拦截与当前冻结桌面矩阵绑定：

```powershell
python -B tests/library/platform/mobile_web/test_mobile_web.py -v
```

## 分端实机执行

1. **Android Chrome**：在已独占预约并完成 USB 调试授权的物理 Android 手机上，使用 [run_android_chrome.py](../../../tests/library/platform/mobile_web/run_android_chrome.py) 投放冻结包，依次完成 4 组（`development/native`、`development/managed`、`shipping/native`、`shipping/managed`）实测并留存 `session.json` 与首读摘要。
2. **iOS Safari**：在可访问同一冻结 `app/` 字节的物理 iPhone / iPad Safari 上完成同样 4 组实测（触摸、触摸取消、旋转、切后台恢复、WebGL2 上下文丢失与恢复、恢复后触摸换色与退出清理），留存 `session.json` 与首读摘要。
3. **统一门禁核验**：按 [移动浏览器验收说明](../../../tests/library/platform/mobile_web/README.md)执行 `verify_mobile.py verify-gate`。仅一端有证时门禁保持 `BLOCKED`，不得合并或外推至另一端。
