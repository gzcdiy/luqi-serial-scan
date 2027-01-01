# 串口通信扫描程序（LuQi Serial Scan）

一个零依赖的 Windows 串口扫描 / Modbus RTU 探测小工具：单文件 exe，中文界面，原生 Win32 编写，**不依赖 .NET、不依赖任何运行库**，Windows 7 / 8 / 10 / 11（32 位、64 位）直接双击运行。

![界面截图](docs/screenshot.png)

## 功能

| 功能 | 说明 |
|---|---|
| 列出串口设备 | 显示端口、设备名、厂商、VID:PID（插拔设备后点「刷新」） |
| 扫描波特率 | 在 1200~115200 逐档发 Modbus RTU 读请求，找出设备能通的波特率 |
| 扫描从站地址 | 指定串口 + 波特率 + 帧格式，逐个地址探测，解析响应寄存器值并校验 CRC |
| 全面扫描 | **帧格式（8N1 / 7N1 / 7N2）× 波特率范围 × 地址范围** 组合探测，一次找到设备参数；只要设备有响应就记为命中（CRC 不符也显示） |
| 开始监听 | 被动显示原始报文（HEX + ASCII），适合非 Modbus 协议先看数据 |
| 手动收发 | 窗口底部串口调试终端：HEX 输入发送，可勾选「发送时追加 CRC16 校验」，日志区实时显示 `[TX]` / `[RX]` |

## 界面说明

- **串口**：下拉选择（端口 + 设备名 + 厂商 + VID:PID）
- **波特率**：扫描从站地址 / 监听 / 手动收发时使用（可下拉选，也可手输任意值）
- **功能码**：03 读保持寄存器（默认）/ 04 读输入寄存器 / 01 读线圈 / 02 读离散输入
- **帧格式**：11 种可选 —— 8N1（默认）、8O1、8E1、8O2、8E2、7N1、7O1、7E1、7N2、7O2、7E2
  - 下拉框选中的帧格式用于：扫描波特率 / 扫描从站地址 / 开始监听 / 手动收发
  - **全面扫描**只遍历 8N1 / 7N1 / 7N2 三种（更快）
- **从站地址**：扫描波特率时探测的地址（默认 1）
- **地址范围**：扫描从站地址 / 全面扫描用的起止地址，**0~255 全地址段**（默认 0~255；每地址约 0.25 秒，扫全 256 个约 1 分钟；0 是广播地址、一般设备不回复，255 为 Modbus 保留地址）
  - 全面扫描时若地址数 > 32 会弹窗确认耗时（3 种帧格式 × 波特率档数 × 地址数；默认 0~255 + 全部 8 档波特率约 25 分钟，建议先把地址范围改小再扫）
- **波特率范围**（全面扫描用）：起始 ~ 结束波特率（默认 1200~115200；范围内按标准档 1200/2400/4800/9600/19200/38400/57600/115200 取值，首尾自定义值也会包含）
- 结果表：类型 / 帧格式 / 波特率 / 从站 / 响应（HEX）/ 解析
- 日志区：逐条过程输出，扫描过程可随时点「停止」
- 命中结果同时追加写入 exe 同目录 `scan_log.txt`

## 探测原理

- 发送 Modbus RTU 读请求：`从站地址 + 功能码 + 起始地址 0x0000 + 数量 0x0001 + CRC16(低字节在前)`
- 响应判据：首字节 = 从站地址 且 CRC16 正确（异常响应 0x8x 也算从站存在）
- 03/04 寄存器值按大端解析：`data[3]<<8 | data[4]`
- 注意：7 位数据帧（7N1/7N2 等）下串口每字符只发 7 位数据，字节最高位会被丢弃 —— 标准 Modbus RTU 从站请用 8 位帧；7 位格式用于 7 位协议设备

## 系统兼容性

- **无任何运行时依赖**：只导入系统 DLL —— KERNEL32 / USER32 / GDI32 / COMCTL32 / SETUPAPI / msvcrt.dll
- PE32（32 位）：32 位系统直接运行，64 位系统通过 WOW64 运行 —— 同一个 exe 覆盖 Win7/10/11 的 x86 与 x64
- 程序清单声明 support Win7/8/8.1/10/11，普通用户权限运行（asInvoker），不需要管理员
- 串口驱动：使用系统自带 usbser / 厂商驱动（CH340、PL2303、FT232 等）

## 从源码构建

工具链：MSYS2 的 mingw-w64 i686 gcc（`pacman -S mingw-w64-i686-gcc`），仅需系统库：

```bash
windres app.rc -O coff -o app.res
i686-w64-mingw32-gcc -O2 -s -DUNICODE -D_UNICODE -municode -mwindows \
    -D_WIN32_WINNT=0x0601 -static serial_scan.c app.res \
    -o serial_scan.exe -lcomctl32 -lsetupapi -luser32 -lgdi32
```

- `src/serial_scan.c` —— 全部源码（Win32 GUI + 串口 + Modbus RTU + SetupAPI 枚举）
- `src/app.rc` / `app.manifest` / `app.ico` —— 资源：图标、清单（supportedOS + Common-Controls 6.0）

生成 exe 约 85KB。

## 捐助支持

如果您觉得本项目对您有帮助，欢迎通过支付宝（Alipay 全球收款码）随意捐助，用于本项目的持续维护。国内外朋友都可以扫码，境外朋友用支持收款码的汇款机构 App 扫码即可自动填充收款人信息。

<img src="docs/assets/alipay-donate.png" width="220" alt="Alipay donate QR code">

If this project helps you, donations via Alipay (global collection QR above) are warmly welcome. International supporters can scan it with a supported remittance app to auto-fill the recipient information.

## 联系与公司信息

- 公司：张家口陆祺智控工程技术有限责任公司（LuQi Smart Control）
- 地址：河北省张家口市涿鹿县
- 电话：0313-6731626
- QQ：21177958

## License

MIT，见 [LICENSE](LICENSE)。
