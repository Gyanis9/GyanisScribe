# OCR 后端选型与状态

本文说明文字识别功能的组件构成、模型与运行库的查找顺序、后端选型规则、识别管线、已知限制与实测读数。

## 组件构成

- `IOcrEngine`：同步识别接口。
- `PpOcrOnnxEngine`：本地识别主后端，使用 PaddleOCR 的 PP-OCRv6 small 模型，推理由 ONNX Runtime 执行。
- `WinRTImageOcrEngine`：Windows 系统识别后端，在本地后端不可用时作为兜底。
- `UnavailableOcrEngine`：降级占位实现，负责向用户说明不可用原因。
- `createOcrEngine()`：后端选型入口。
- 测试用例按三层分布：`tests/Core/Ocr/`、`tests/Gui/Ocr/`、`tests/Plugins/OcrEngines/`。用例条数以实际文件为准，本文不记录具体数量，以免每次增删都需同步修改。

## 结果导出与语言标签

识别结果支持导出为 TXT 与 JSON。JSON 包含语言、平均置信度（`averageConfidence`）、图像尺寸（`imageSize`）与逐词方框；后端不提供置信度时，该字段为 `null`，界面对应单元格显示「未提供」，不显示为 0%。

对外语言标签仅有 `zh-Hans` 与 `en` 两个；界面与提示里显示的是 `Core::ocrLanguageLabel()` 给出的正式语言名（简体中文、English），标签只出现在配置、导出与后端映射里。只有识别模型使用这份中英混合字表，检测模型不使用字表；标签按请求值记录进结果，两种标签走同一条识别路径。

## 模型与运行库的位置

### 模型文件

模型共三件，文件名固定为引擎常量：

| 文件 | 用途 |
| --- | --- |
| `PP-OCRv6_det_small.onnx` | 文本检测 |
| `PP-OCRv6_rec_small.onnx` | 文本识别 |
| `ppocrv6_dict.txt` | 字表，共 18708 条 |

三件模型的上游为 ModelScope 上 `RapidAI/RapidOCR` 仓库的 `v3.10.0` 标签。模型由百度 PaddleOCR 的 PP-OCRv6 训练，并由 RapidOCR（RapidAI）转换为 ONNX。三件文件的上游地址、SHA-256 与实测模型签名记录在 `vendor/PpocrModels/PROVENANCE.md`。

### 查找顺序

模型目录的查找顺序由 `OcrEngineFactory` 决定：

1. 设置项 `Ocr/ModelDirectory`，仅在非空时参与查找。
2. 程序目录下的 `ppocr`，即随包分发的模型目录。
3. 应用数据目录下的 `ppocr`。

三件文件均存在且非空，才算一处可用目录；缺件、空文件与目录不存在均跳过。所有候选目录都不完整时，错误信息列出每个候选的路径与缺失文件。该顺序由 `OcrFixture.PpOcrModelCandidatesPutBundledDirectoryBeforeUserData` 钉住，随包目录必须排在用户数据目录之前。

### 运行库加载顺序

`onnxruntime.dll` 的版本为 1.32.0，目标平台为 Windows x64 CPU，加载顺序如下：

1. 环境变量 `GYANISSCRIBE_ONNXRUNTIME_DLL` 指定的路径。该变量一旦设置则只走此路径，文件不存在时直接失败，不回落。
2. 程序目录。
3. 系统搜索路径。

构建期不链接导入库，接口表通过 `LoadLibrary` 与 `OrtGetApiBase` 在运行期获取。文件损坏、缺少 `OrtGetApiBase`、接口版本与 `ORT_API_VERSION` 不符，均按「运行库不可用」报告中文原因。

### 设置与分发

设置界面的「设置 → 文字识别」页提供「识别语言」与「模型目录」两项。说明行写明：「可识别的文字取决于识别模型。目录留空时按程序目录与应用数据目录查找。」模型目录的默认展示值为应用数据目录下的 `ppocr`。

模型与运行库均以 vendored 形式入库（`vendor/PpocrModels/`、`vendor/OnnxRuntime/`），构建期不从网络下载。打包脚本将模型复制到安装包的 `ppocr/` 目录，将运行库复制到程序目录。开发树的 `DeployQtRuntime` 目标同样把三件模型放置到可执行文件旁的 `build/debug/bin/ppocr`，与安装包使用同一套布局，避免开发树静默回落到系统识别。

## 后端选型顺序

`createOcrEngine()` 的选型顺序为：优先返回 `PpOcrOnnxEngine`，条件是模型目录完整且运行库加载成功；否则询问 `WinRTImageOcrEngine`，该后端受宏 `GYANISSCRIBE_HAS_WINRT_OCR` 控制，Windows 构建会编入；两者均不可用时落到 `UnavailableOcrEngine`。

不可用原因分两种情况处理：

- 没有完整的模型目录时，工厂逐个候选列出缺失文件。
- 模型目录完整但运行库加载失败时，使用引擎自身报告的原因。

系统识别也不可用时，两段原因以换行拼接后交给降级占位实现。

Debug 与 Release 两档构建编入同一组后端，依赖图不按 `build_type` 分岔；条件编译只剩「该档位是否包含系统识别」，本工程的 Windows 两档均包含。

## 识别管线

1. **检测**：`buildDetInput` 将原图长边等比缩放至 1280，1280 为通用上限，模型输入尺寸全动态；随后补黑边至 32 的倍数，以匹配主干网络的 32 倍下采样；最后按 B、G、R 通道平面归一化，使用 ImageNet 均值与方差。训练输入为 BGR，因此 0.485 对应 B 通道。检测模型输出概率图，`extractTextBoxes` 按阈值 0.3、最小面积与外扩系数 0.2 提取连通域，将检测框折回原图坐标并按阅读顺序排列。
2. **识别**：逐框裁剪图像，`buildRecInput` 将高度固定为 48，宽度按长宽比换算，下限 16、上限 2400，像素线性映射到 [-1, 1]。识别模型输出「时间步 × 18710 类」，其中 18710 为字表 18708 条、blank 与空格之和。`decodeCtc` 采用贪心 CTC 解码：逐步取最大类、合并重复、去除 blank。
3. **结果拼接**：一个检测框输出一行，`line.words` 只包含一个词，即文本与裁剪框。`averageConfidence` 为按字符数加权的平均识别置信度；整行未能识别时留空。
4. **线程**：`RecognitionRunner` 将同步接口调度到 Qt 全局线程池。同一时刻只执行一次识别：会话在首次识别时创建并复用，同一后端不做并发保护。
5. **预处理**：仅系统识别后端执行「灰度转换 → 最近邻放大（上限 2 倍）」；PaddleOCR 直接使用原图，缩放与归一化均在 `PpOcrInput` 中按模型要求完成，不执行二值化与去噪。

## 已知限制

- 没有方向分类模型（cls）：倒置或旋转 90° 的文字不会自动转正，可能无法识别或识别错误。
- 识别输入宽度上限为 2400，高度为 48，约合 50:1 的长宽比。更长的文本行会被横向压缩至上限后再送入识别，字迹变窄，准确率下降。
- 一个检测框只输出一行：框内多行文本会被压成一行，换行信息丢失；同一行被连通域切碎时会拆分为多行。
- 行聚合采用两两纵向重叠的传递闭包：特别高的检测框可能把上下多行串联为一行；同排相邻框之间的连接不会中断。
- 字表之外的类别索引（大于「字表条数 + 1」）在解码时直接跳过，不计入置信度。
- 检测模型按全动态尺寸接收输入（长边 1280，补齐到 32 的倍数）。随包模型为 `[-1, 3, -1, -1]` 全动态尺寸；若替换为固定 H/W 的检测模型，仅在输入尺寸正好匹配时可用，属部分支持。
- 不做自动反色：深底浅字的图像按原样识别，需由上游先行处理。
- 最小边长为 8：小于 8×8 的图像直接报告「图片太小或为空」。
- 模型与运行库缺一不可：缺件时报告中文「原因 + 替代做法」，不以空结果冒充「未识别到文字」。

## 性能读数

读数用例为 `PpOcrOnnxEngineFixture.ReportsMedianCostOfA4kImage`：在 3840×2160 白底图上放置一行 96 磅数字，识别 3 轮取中位数，只记录读数，不断言时间。

本机 Debug 档于 2026-11-14 连跑三次，中位数分别为 **415.0 / 536.6 / 480.2ms**，各次最小值 219.6 / 375.9 / 406.1ms，最大值 800.2 / 644.0 / 621.5ms。每轮第一次识别包含模型与运行库的冷启动，因此同一台机器的三次读数也可能相差百余毫秒。

测试机器：Intel Core i5-14600KF（14 核 20 线程）、32 GB 内存、Windows 11 专业工作站 10.0.26300、Qt 6.12.0 msvc2022_64、单屏 2560×1440。Debug 档读数只可与同档位比较；更换机器或档位后读数随之变化。

### 分发载荷净变化

| 项 | 字节数 | 约 |
| --- | ---: | ---: |
| 新增：PP-OCRv6 三件模型（det 9,929,594 + rec 21,234,383 + 字表 74,947） | 31,238,924 | 31.2 MB |
| 新增：`onnxruntime.dll`（1.32.0，Windows x64 CPU） | 22,668,600 | 22.7 MB |
| 移除：`vendor/Tessdata` 两份语言包（chi_sim 2,469,156 + eng 4,113,088） | 6,582,244 | 6.6 MB |
| 净变化 | **+47,325,280** | **+47.3 MB** |

安装器与安装目录的实际体积未重新测量。本仓库的门禁规则禁止运行 Release 与 `scripts/WindowsPackage.ps1`，没有新包可供测量，上表按入库文件的字节数计算载荷差。该数值超出规格中 ±20 MB 的估计，是否接受留待用户决定。

## Windows.Media.Ocr：系统识别兜底

`WinRTImageOcrEngine` 调用系统组件 `Windows.Media.Ocr`，在 `createOcrEngine()` 中排在 PaddleOCR 之后作为兜底。该后端不要求用户放置模型，语言包由 Windows 自行管理。本机实测 `AvailableRecognizerLanguages` 返回 `zh-Hans-CN`，`TryCreateFromUserProfileLanguages()` 可创建识别器。语言匹配按对外标签的分段前缀判断，`zh-Hans` 对 `zh-Hans-CN` 成立；词表仍为 `supportedOcrLanguageTags()`，界面层不接触映射关系。

- **编译条件**：`if (WIN32 AND MSVC)`，宏 `GYANISSCRIBE_HAS_WINRT_OCR` 以 PUBLIC 方式发布，供用例判断该档位是否包含系统识别。
- **投影头来源**：C++/WinRT 投影头以 vendored 形式存放于 `vendor/WinRt/winrt/`，共 62 个头文件、3.7 MB，许可证为 MIT。生成命令为 `G:\Windows Kits\10\bin\10.0.26100.0\x64\cppwinrt.exe -input 10.0.26100.0+ -base -output <目录>`。随后从 `base.h`、`Windows.Foundation.h`、`Windows.Foundation.Collections.h`、`Windows.Globalization.h`、`Windows.Graphics.Imaging.h`、`Windows.Media.Ocr.h`、`Windows.Storage.Streams.h` 出发，按 `#include <winrt/...>` 取传递闭包。`-include` 参数不会减少文件，实测仍输出全部 342 个文件、共 84 MB。闭包脚本落盘后必须执行一次真实编译验证。
- **外部头处理**：上述生成头必须按外部头处理，使用 `target_include_directories(... SYSTEM PRIVATE)` 与 `/external:W0`；否则本项目的 `/W4 /WX` 会被 vendor 代码的警告淹没。仅设置 SYSTEM 而不调整告警档位仍会失败。
- **四个必须保持的实现约束**：
  1. `winrt/Windows.Foundation.Collections.h` 必须排在其它投影头之前，否则任何 `.Size()` 或 `.GetAt()` 调用都会触发 C3779「auto 返回函数必须先定义」。
  2. `Buffer(容量)` 创建后长度为 0，写入字节后必须调用 `buffer.Length(n)`。省略此调用会向流写入 0 字节，解码器收到空流；现场症状为进程以 `0xC0000409` 直接退出，stdout 缓冲区中的输出尚未来得及写入。
  3. 当前 SDK 的 `robuffer.h` 将 `IBufferByteAccess` 声明在 `Windows::Storage::Streams` 下，而非 `ABI::Windows::…`；按旧样例写 `ABI::` 会报告「未声明的标识符」。
  4. 所有 WinRT 调用都在一次性线程上执行，并在该线程调用 `init_apartment(multi_threaded)`。Qt 界面线程为 STA，`.get()` 会在调用线程上等待异步完成；在 STA 上等待自身消息泵会造成死锁。
- **图像尺寸上限**：图像超过系统上限（`MaxImageDimension`，实测 10000）时报告错误并给出尺寸，不做静默缩放。缩放会使词框坐标与用户看到的图像不在同一坐标系，而结果窗口的「点文字定位」依赖这套坐标。
- **与契约的对齐**：系统返回逐词方框（`OcrWord::boundingBox` 有值），但不提供逐词置信度，因此 `averageConfidence` 恒为 0，界面按「后端给不出」显示。行框由词框并集计算。
- **用例有效性**：`tests/Plugins/OcrEngines/TestWinRTImageOcrEngine.cpp` 中「读出画上去的数字」用例确实运行系统识别后才通过，并非跳过。该判据可被证伪：移除「实现约束」第 2 条中的 `Length()` 调用，失败点正好落在该用例。

## 许可证

| 组件 | 许可 | 备注 |
| --- | --- | --- |
| PaddleOCR（PP-OCRv6 small 模型） | Apache-2.0 | 模型由百度 PaddleOCR 训练，RapidOCR 转换为 ONNX。已随包发布：`vendor/PpocrModels/` 下三件进入安装包的 `ppocr/`，许可证正文在 `licenses/PaddleOCR-Apache-2.0.txt` |
| RapidOCR | Apache-2.0 | 模型转换与分发的上游（ModelScope `RapidAI/RapidOCR` 标签 `v3.10.0`）；许可证正文在 `licenses/RapidOCR-Apache-2.0.txt` |
| ONNX Runtime | MIT（Microsoft） | 推理运行库 1.32.0；`onnxruntime.dll` 随包置于程序目录，许可证正文在 `licenses/OnnxRuntime-MIT.txt` |
| Windows.Media.Ocr | 系统组件，不随本程序分发 | 仅调用系统 API，不引入第三方代码 |
| C++/WinRT 投影头（`vendor/WinRt`） | MIT（微软 cppwinrt 生成） | 仅在 Windows 档参与编译；编译进本程序的是本项目代码，头文件本身不随包分发 |

第三方组件的完整清单统一列于交付文档。
