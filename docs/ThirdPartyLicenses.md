# 第三方组件与许可证

本清单列出随软件分发或与软件一同安装的全部第三方组件。图标、界面文案与代码均为本项目原创，不含任何第三方美术资源；交互设计参考同类工具，但未复制其代码、图标、界面素材或商标。

## 随构建链接的组件

| 组件 | 版本 | 许可证 | 用途 | 分发方式 |
| --- | --- | --- | --- | --- |
| Qt 6（Core / Gui / Widgets / Concurrent / Svg / Network / PrintSupport） | 6.12.0 | LGPL-3.0（或商业授权） | 界面、图像、SVG 图标、文字识别工作线程、本地套接字 | 动态链接 DLL |
| spdlog | 由 `conandata.yml` 钉住 | MIT | 日志 | 静态或动态链接，由 Conan 决定 |
| GoogleTest | 由 `conandata.yml` 钉住 | BSD-3-Clause | 单元测试 | 仅进入测试可执行体，不随产品分发 |
| zxing-cpp | 3.1.1（由 `conandata.yml` 钉住） | Apache-2.0 | 二维码与条形码识别 | 静态链接，许可证正文见 `licenses/Zxing-Apache-2.0.txt` |
| C++/WinRT 投影头 | cppwinrt v2.0.250303.5，由 Windows SDK 10.0.26100.0 元数据生成 | MIT | Windows 系统识别的编译期投影 | vendored 于 `vendor/WinRt/`，仅参与编译，不作为独立组件分发 |
| Visual C++ 运行库 | 与编译器同版本（本机 14.51.36231，按版本号取） | Microsoft 再分发条款：允许随应用程序分发运行库 | 本程序可执行体与 Qt 组件均依赖 | 打包时从工具链复制五份到可执行体同目录（app-local） |

### Qt 的 LGPL 路线

Qt 采用 LGPL-3.0 的「动态链接 + 可替换」路线：用户获得的是 Qt DLL，可自行替换为同版本库。构建脚本不静态链接 Qt，也不做只读合并。若产品需要在禁用逆向工程的场合分发，须取得商业授权；该事项属于发布方的决定，代码侧不做假设。

### Visual C++ 运行库

随包包含 `vcruntime140.dll`、`vcruntime140_1.dll`、`msvcp140.dll`、`msvcp140_1.dll` 与 `msvcp140_2.dll` 五份运行库。本程序可执行体导入 `MSVCP140.dll` 与 `VCRUNTIME140.dll`（含 `_1`、`_2` 两份），这些文件不属于 Windows 自带的系统映像，新装机上要么预装 redist，要么程序无法启动。

打包脚本按编译器版本，从工具链的 `VC\Redist\MSVC\<版本>\onecore\x64\Microsoft.VC145.CRT` 取这五份，放置到可执行体同一目录。Windows 优先搜索程序目录，因此加载的是随包副本；缺少任一件时立即中止打包。UCRT（`api-ms-win-crt-*`）不复制，由 Windows 10/11 自带。实测表明，`windeployqt --compiler-runtime` 在这套 Qt 上不会部署任何 CRT，因此由打包脚本自行复制。

## 文字识别：模型与运行库（随包分发，不链接）

| 组件 | 版本 | 许可证 | 用途 | 分发方式 |
| --- | --- | --- | --- | --- |
| ONNX Runtime | 1.32.0（Windows x64 CPU） | MIT | 本地推理运行库，承载 PP-OCR 检测与识别模型 | `onnxruntime.dll` 置于可执行体同目录，运行期通过 `LoadLibrary` 动态加载；来源与 SHA-256 见 `vendor/OnnxRuntime/PROVENANCE.md` |
| PP-OCRv6 small 模型（检测、识别与字表三件） | ModelScope `RapidAI/RapidOCR` 标签 `v3.10.0`，转换自百度 PaddleOCR PP-OCRv6 | Apache-2.0 | 本地文字识别（检测与逐行识别） | 随包发布于程序目录的 `ppocr/` 子目录；上游地址、SHA-256 与模型签名见 `vendor/PpocrModels/PROVENANCE.md` |

模型由百度 PaddleOCR 的 PP-OCRv6 训练，RapidOCR（RapidAI）将训练权重转换为 ONNX，并经 ModelScope 的 `RapidAI/RapidOCR` 仓库分发。PaddleOCR 与 RapidOCR 两个上游均采用 Apache-2.0，转换产物沿用同一许可，归属随两个上游确定。

三件模型（`PP-OCRv6_det_small.onnx`、`PP-OCRv6_rec_small.onnx`、`ppocrv6_dict.txt`）随安装包分发，位于程序目录的 `ppocr` 子目录。软件要求「装完即用」，不能将放置模型留给用户。

查找顺序记录于 `docs/OcrBackends.md`：设置项 `Ocr/ModelDirectory` → 程序目录下的 `ppocr` → 应用数据目录下的 `ppocr`。`onnxruntime.dll` 同样随包置于程序目录，加载顺序为环境变量 `GYANISSCRIBE_ONNXRUNTIME_DLL` → 程序目录 → 系统搜索路径。

缺少模型或运行库时，识别功能明确报告「不可用」并列出已查找的位置，不以空结果伪装为可用。PaddleOCR 不可用时回落到 Windows 系统识别；系统识别使用 Windows 自带的语言包（设置 → 时间和语言 → 语音 →「光学字符识别」），无需向任何目录放置文件。

## 录屏用的 FFmpeg（随包分发，但不链接）

录屏的编码步骤调用 `ffmpeg` 可执行文件，由 `QProcess` 启动进程。查找顺序为程序目录中的随包版本 → `PATH`。安装包自带该文件，用户无需另行安装。

本项目不链接 FFmpeg 或 x264 的任何库，也不将其代码并入本程序。这属于「聚合分发」而非衍生作品，因此 GPL 不传染本软件源码；但既然随包分发了 GPL 构建，就须按 GPL 第三条交付对应源码：

- 随包的是未经修改的官方构建（gyan.dev，版本由 `scripts/FetchFfmpeg.ps1` 中的 `$version` 钉住），其对应源码由上游公开发布，可从 FFmpeg 官网的 releases 页面获取同一版本。
- 许可证正文位于 `licenses/FFmpeg-GPL-3.0.txt`。
- `scripts/FetchFfmpeg.ps1` 按固定 URL 下载并核对 SHA-256，校验通过后才允许打包；校验失败或下载失败时中止打包，不允许产出「能安装但无法录屏」的包。

该方案以包体积为代价（`ffmpeg` 单文件约百 MB 级），换取任意干净机器安装后即可录屏，且用户更换 FFmpeg 版本不影响本程序构建。

## 图标与美术资源

`src/Gui/Resources/Icons/*.svg` 全部由本项目生成并拥有：统一使用 24×24 视框、2px 描边、圆头圆角，颜色由 `IconProvider` 在运行时按主题替换 `currentColor`。`src/Gui/Resources/Brand/` 下的品牌图使用固定品牌色，不参与主题替换。资源中不含表情符号、字体图标、外部图片或 base64 嵌入。若日后引入任何第三方图标，必须在本页新增一行并注明许可证。

## 本页之外的义务

- 发布静态链接的组件时，须按对应许可证提供目标文件或再分发权。
- 修改第三方源码时，必须在本页注明来源与改动位置。
- 随包内容由 `scripts/WindowsPackage.ps1` 准备，缺少任一件即中止打包，包含：
  - `LICENSE.txt`：本软件的最终用户许可协议，安装器的许可页即为该文件。
  - `licenses/` 下各第三方许可证正文。
  - `README.md` 与 `docs/` 下的三份参考页（UserGuide、OcrBackends、ThirdPartyLicenses）；开发说明、路线图与内部需求文档不随包分发。
  - Qt 运行时与插件、英文语言包 `.qm`、`ppocr/`（检测、识别与字表三件）、`onnxruntime.dll`、`ffmpeg.exe`，以及 VC++ 运行库五份（与可执行体同目录）。
- VC++ 运行库不附带许可证正文文件。本机工具链的 Redist 目录中没有可 vendored 的正文（实测 `find … -iname "*license*"` 无命中），再分发条款允许随应用分发运行库，但未提供可复制的文本。因此该项仅在本页记录条款依据与取件路径，不编造 URL，也不将 Visual Studio 的最终用户许可协议整份放入安装包。
- `licenses/` 中的正文均已 vendored 入库，打包不依赖联网取件。URL 全部钉到具体版本，每份正文同时钉死 SHA-256；已有文件与重新取回的文件都按哈希与标记行双重校验，不匹配即失败。缺件或取回内容不是 pinned 许可证时，由 `scripts/FetchLicenses.ps1` 重新获取；「下载失败留下的 404 页面」或只含同样标题的截断文件都会被识别为缺陷。

各组件与许可证正文的对应关系如下：

| 组件 | 许可证正文 |
| --- | --- |
| Qt | `Qt-LGPL-3.0.txt` |
| FFmpeg | `FFmpeg-GPL-3.0.txt` |
| ONNX Runtime 1.32.0 | `OnnxRuntime-MIT.txt` |
| PaddleOCR 与 RapidOCR | `PaddleOCR-Apache-2.0.txt`、`RapidOCR-Apache-2.0.txt` |
| spdlog 1.17.0 | `Spdlog-MIT.txt` |
| GoogleTest 1.17.0 | `GoogleTest-BSD-3-Clause.txt` |
| C++/WinRT 投影 | `WinRtProjection-MIT.txt` |

C++/WinRT 投影的许可证正文钉到标签 `2.0.250303.1`：本项目生成的投影版本为 `2.0.250303.5`，该版本仅以 NuGet 包发布，没有对应标签，而两个版本中的 MIT 正文逐字节相同；此结论由 `cmp` 实测得出。GoogleTest 与 C++/WinRT 投影不进入产品包（前者仅进入测试可执行体，后者仅参与编译），许可证正文一并放在此处，以便清单中列出的每个组件都能查到原文。

本页仅说明第三方组件；本软件自身的授权条款见仓库根目录的 `LICENSE.txt`。
