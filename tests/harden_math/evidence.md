# Foundation 二维数学加固

2026-12-15 范围调整后仅静态核查。旧版混合测试的摘要和检查数不能用作当前验收结果。原件保存在 `C:/AA/.temp/NovaEngine/fix1215/scene/pruned/tests/harden_math`。

- `MATH-H00` 检查 Foundation 链接与版本标记。
- [MATH-H01 至 H04](test_vec_rect_2d.cpp) 保留向量、矩形、仿射变换、整数极值和确定性随机序列的原有用例。
- [MATH-H12](test_affine_parity.cpp) 保留 256 组向量与矩形输入，每轮按原顺序取 18 个随机数。每组另测带镜像、错切和位移的仿射变换，对照 Mat3 求逆，逐组检查四个采样点和内存释放。
- [验证驱动](verify.py) 核对六个编号及逐项结果，保留位摘要比对、导入检查、泄漏负例和诊断构建。新结果待复跑。

```powershell
python -B tests/harden_math/verify.py --output C:/AA/.temp/NovaEngine/offline2d/harden_math
```
