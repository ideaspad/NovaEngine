# 给已封存的 Windows 游戏更新业务

[PLROUND-02](../../../../specs/012-game/work.md) · [随包 A 的四份安装](../../../../specs/012-game/evidence/TASK-012-12.md) · [冷启动与故障恢复](../../../../specs/012-game/contracts/recovery.md) · [本地签发工具](../../../../hosts/windows/application/boot/README.md)

先用[封存工具](../seal/README.md)独立复核四档安装与实玩记录。取得收据及单独保存的收据、SDK 清单摘要后，才在每款游戏的独立目录中编写下一版业务。以下命令在仓库根用 Windows x64、Python 3.11+、.NET SDK 10.0.405 和 10.0.16 运行时执行。原工程输入须与 A 的源包逐字节相同，包括换行。原安装和试改副本分开保存。

## 先编译一份

把 `$project` 指向原工程根，`$overlay` 指向本次业务变更目录。以星潮为例，两者分别为 `games/Starfall` 和 `games/updates/Starfall/B`。变更目录只放本次替换或新增的完整 C# 文件，保留从 `Application/` 开始的相对路径，仍属于原声明中的业务源目录。不要放入工程声明、资源、类型、签发材料或编译结果。星港使用自己的原工程、变更和安装。

`$app` 是已安装的一个档位，目录内可以直接看到游戏 EXE。`$receipt` 指向含四份记录的 `receipt.json`。`$receiptPin` 和 `$sdkPin` 取独立交接值。`$dotnet` 指向已核对的 dotnet.exe。`$trial`、`$release` 均使用尚不存在的独立仓外目录。

~~~powershell
$tool = 'tools/cli/verify/round/update.py'
$inputs = @('--project', $project, '--overlay', $overlay, '--app', $app,
            '--receipt', $receipt, '--receipt-pin', $receiptPin, '--sdk-pin', $sdkPin,
            '--version', 'B')
$built = python -I -B -S -X utf8 $tool @inputs --dotnet $dotnet --out $trial --compile-only
if ($LASTEXITCODE) { throw 'business build failed' }
$trialPin = ($built | ConvertFrom-Json).pin
python -I -B -S -X utf8 $tool @inputs --check $trial --pin $trialPin
if ($LASTEXITCODE) { throw 'business module changed' }
~~~

命令按收据中的清单摘要识别游戏和档位，用已封存的公开身份核验 A 的签名、宿主与完整文件表，包含开发档可编辑内容。仅在私有副本中合入变更，按同版 [SDK 编译规则](../../../../sdk/packaging/application/build/README.md)比对实际 C# 输入和档位开关。编译只引用已安装档位对应的程序集副本，输出单独的 `Game.Business.dll`。控制台返回的 `pin` 是 `update.json` 的 SHA-256，`modulePin` 是模块的 SHA-256。只编译结果没有候选和签名。

## 同一签发者交付候选

签发者指定已核对的 `$issuer`（Nova.Issuer.dll）和该应用已使用的本地试验身份路径 `$signer`，在独立目录重编译。只有既有签发工具打开私件。请保留签发环境，勿将私件随交付物分发。修正版应选取新的版本号，并独立保留对应源码与摘要。

~~~powershell
$issued = python -I -B -S -X utf8 $tool @inputs --dotnet $dotnet --issuer $issuer --signer $signer --out $release
if ($LASTEXITCODE) { throw 'business signing failed' }
$summary = $issued | ConvertFrom-Json
if ($summary.modulePin -ne ($built | ConvertFrom-Json).modulePin) { throw 'different compiled input' }
python -I -B -S -X utf8 $tool @inputs --check $release --pin $summary.pin
if ($LASTEXITCODE) { throw 'candidate verification failed' }
~~~

只交付核对成功的 `candidate/`、同级 `update.json` 和独立记录的摘要。`candidate/` 恰有业务 DLL、`manifest.json` 和 `manifest.sig`。保留 `work/` 在构建机用于诊断，签发后搬迁复验不需要它。验收方按同一组输入执行 `--check`，无需私件。命令复核模块和清单、原安装、源输入与变更，既不暂存也不启动游戏。正式暂存、冷启确认、离线再开和两作独立实玩按恢复契约另验。

## 独立复测

~~~powershell
python -B -m unittest discover -s tests/play/desktop/build_update -p "test_*.py"
python -I -B -S -X utf8 tests/play/desktop/build_update/issuer_smoke.py --dotnet $dotnet --out $counter
~~~

单测使用临时夹具，签名部分需要 Windows CNG 和 PowerShell 7。第二条在新仓外目录 `$counter` 复用[计数器测试](../../../../tests/play/flow/boot/README.md)新建独立试验身份，验证签发、装入、确认、再启动及原安装不变。保留 `calls.json` 供复核，测试目录内的私件不得归档到项目或对外交付。该记录只覆盖 CPU 计数器。
