# 专业分析与配置维护

## 使用入口

- 选中设备或接线台来源，按 `i` 打开诊断。
- 空格暂停/继续综合响度 I；选择综合计量行后按 `Enter` 也可切换。
- 在普通计量行按 `Enter` 清零响度、真峰值、普通电平计数和近期事件。
- `f` 开关频谱。列表可滚动；`F1` 显示当前帮助，`F4` 显示右侧详情。
- 大写 `O` 打开“配置与维护”；诊断列表末尾也有入口。
- `F3` 的通知历史保留完整输出路径和失败信息。

`diagnostics`、`manage-maintenance` 均可在 `[binds]` 重映射。帮助显示实际按键。
计量、维护和导入预览均支持中英文切换和窗口缩放。

## LUFS 和真峰值

计量在打开节点诊断或运行 `analyze` 时启用，关闭诊断即释放对应分析器。
普通音量条、`meter` 和自动化条件中的轻量电平表继续使用原采样计量。

| 读数 | 算法与含义 |
| --- | --- |
| 瞬时 M | K 加权后最近 400 ms 能量，100 ms 更新，无门限 |
| 短时 S | K 加权后最近 3 秒能量，100 ms 更新，无门限 |
| 综合 I | 400 ms 分块、75% 重叠；先用 −70 LUFS 绝对门限，再用绝对门限平均响度以下 10 LU 的相对门限 |
| 最大 M/S | 从开始/复位起的最大瞬时、短时响度 |
| 真峰值 | BS.1770 的 48 抽头、四相插值器，4 倍过采样；各声道显示当前窗口与累计最大值，单位 dBTP |

K 加权包含预滤波和高通两级滤波器。前方声道权重为 1，常规环绕声道为 1.41，
LFE 不计入 LUFS，但仍有独立真峰值读数。支持标准单声道、立体声、5.1/7.1 等
最多 8 声道布局；无法识别的多声道映射明确显示 LUFS 不可用。

分析流通过 PipeWire 请求 **48 kHz** 数据，使用规范给出的 48 kHz 系数。
其他采样率来源由 PipeWire 转换后分析，读数对应转换后的监听信号。
M/S 在完整时间窗到达后才提供读数；静音、尚未形成的窗在 CLI JSON 中为 `null`。
CLI 的 `true_peak_dbtp` 是本次测量累计最大值，能够大于 0 dBTP。

暂停只影响 I 的收集与计时时长，M/S 和真峰值继续运行。继续后先积累新的
400 ms 综合计量窗，暂停期间的声音不会混入 I。复位保留当前暂停和频谱开关。
实时 I 最多每秒重新计算一次，CLI 结束时强制更新。

I 保存原始分块能量并精确重新计算门限，不使用响度直方图近似。预留约 **6.6 MiB**
地址空间，随实际分块写入逐步占用物理内存；单次累计最多 **24 小时有效采集**。
达到上限后保留 I，M/S、真峰值和频谱继续运行；复位可开始新测量。

```sh
pipemixer --json analyze NODE_NAME 5000
pipemixer --json analyze NODE_NAME 5000 --spectrum
```

时长为 100～60000 ms，默认 3000 ms；时长不足 3 秒时没有短时读数。

方法参考 [ITU-R BS.1770-5](https://www.itu.int/rec/R-REC-BS.1770/en) 和
[EBU Tech 3341 v4](https://tech.ebu.ch/publications/tech3341/)。本次验证使用按规范
生成的校准音及门限、环绕声和真峰值用例，具体测试和误差见下文。当前提供
M/S/I 和真峰值，未实现 LRA；这些测试不构成完整 EBU Mode 符合性认证。

## 可选频谱

频谱默认关闭。开启后每 100 ms 对最近 2048 个采样点使用 Hann 窗和 FFT，
频率间隔为 **23.4375 Hz**，将单边功率合并到 16 个频段：

`32、50、80、125、200、315、500、800、1000、1600、2500、4000、6300、10000、16000、20000 Hz`。

频段边界取相邻中心频率的几何平均值，显示的是声道平均功率 **dBFS RMS**。
先分别计算各声道功率再合并，反相立体声不会相消。功率按 FFT 和 Hann 窗能量
归一化，满幅正弦波总功率约 −3.01 dBFS RMS。
低频分辨率受 FFT 长度限制；当前界面采用频段数值，便于在窄终端滚动查看。

## 配置导出与导入

“导出全部配置”直接生成包，保存到：

`$XDG_STATE_HOME/pipemixer/backups/config-时间-进程号.tar`

未设置 `XDG_STATE_HOME` 时使用 `~/.local/state`。CLI 可指定一个尚不存在的目标：

```sh
pipemixer export-config /mnt/backup/room-a.tar
pipemixer --json preview-config-import /mnt/backup/room-a.tar
pipemixer import-config /mnt/backup/room-a.tar --replace
```

导出范围是 `$XDG_CONFIG_HOME/pipemixer`，默认 `~/.config/pipemixer`，包括：

- `pipemixer.ini`、`scenes/`、`startup-scene` 和场景加载前快照。
- `rules/`、`monitors/`、`labels/` 中的规则、监听和中文显示名/备注。
- `automation.json`、`automation-enabled` 以及该目录中的其他常规文件。

排除 `.lock`、`*.lock`、`.tmp-*` 和 `.label-*` 临时文件。配置目录中的所有
常规文件均按配置内容处理；使用 `-c` 指向目录外的自定义 INI 文件需单独保存。
默认录音、外部文件、运行时恢复/引擎状态和当前硬件状态不在配置包内。
若要保存实时音频布局，应先保存场景，再导出配置包。

TUI 中输入包路径后，首先进行完整性和格式校验，再列出新增、替换、删除及未变
文件数，逐项展示变更路径。默认选中“取消导入”，选择确认替换后才会应用。
导入是**整目录替换**：包中没有的现有文件会移入备份目录。

预览绑定当前配置内容、包内容和配置目录。任一内容变化后，TUI 拒绝旧预览。
脚本也可将 JSON 预览结果的 `token` 传给导入：

```sh
pipemixer import-config /mnt/backup/room-a.tar --replace --expect TOKEN
```

导入流程：在同一文件系统构建临时目录 → 子进程校验所有已管理的配置格式和开机
场景引用 → 检查预览是否过期 → 与配置写入/场景操作协调 → 原子交换目录 → 保留
原目录为 `$XDG_CONFIG_HOME/pipemixer.before-import-*` → 同步目录。
发生备份重命名或最终同步失败时，尝试恢复原目录；异常恢复路径会在错误中明确显示。
已经存在的配置包不会被覆盖。

导入不加载场景。运行中的路由和自动化引擎会重新读取配置；快捷键、语言默认值
和布局设置在重启 TUI 后生效。恢复旧配置可先将保留目录作为配置目录导出，再导入：

```sh
mkdir -p /tmp/room-old-config
# 将备份目录复制为 /tmp/room-old-config/pipemixer 后：
XDG_CONFIG_HOME=/tmp/room-old-config pipemixer export-config /mnt/backup/room-old.tar
pipemixer import-config /mnt/backup/room-old.tar --replace
```

配置包为标准未压缩 **ustar**，包含 `manifest.json` 和 `config/`。
清单版本为 1，记录每个文件的路径、长度和 SHA-256；可用普通 `tar` 查看或解包。
SHA-256 用于检测包损坏，参考 [NIST FIPS 180-4](https://csrc.nist.gov/pubs/fips/180-4/upd1/final)。

限制为 1024 个数据文件、单文件 4 MiB、总内容 16 MiB、含 `config/` 前缀的路径
最多 240 字节、单个路径分量最多 100 字节、配置子目录深度最多 8 级。
符号/硬链接、特殊文件、重复路径、绝对或越界路径、未知版本
和不匹配校验和会被拒绝。导入保留各配置格式原有的更严格大小/内容限制。
导出包权限为 `0600`，导入文件与目录分别为 `0600`/`0700`。
目录交换依赖 Linux `renameat2` 和文件系统支持，不支持时保留原配置并报错。

## 一键诊断包

选择“生成诊断包”，或执行：

```sh
pipemixer diagnostic-package
pipemixer --json diagnostic-package /mnt/backup/audio-problem.tar
tar -tf /mnt/backup/audio-problem.tar
```

默认保存到 `$XDG_STATE_HOME/pipemixer/support/`，文件权限 `0600`。
TUI 在后台收集并显示当前步骤，操作期间可浏览帮助、切换语言或关闭菜单；退出
TUI 时等待收集完成。配置导出/导入也采用相同后台操作方式。

包内包含配置快照、程序版本、音频图、性能/异常、路由与监听、自动化、历史缓存、
回放、重连恢复、默认设备报告，及 CPU/内存/系统摘要。各命令报告记录退出码、
是否超时/截断和原始输出；单项限时 2400 ms、输出最多 128 KiB。
最多收集 16 个应用日志，各取末尾 64 KiB。
PipeWire 断开或个别报告失败时仍生成包，配置读取不完整时也会在包内注明。
收集器不会捕获音频 PCM、读取录音目录、进程环境或 SSH 文件。

## 本次验证

本地 ASan/UBSan 测试覆盖：1 kHz −23/−33 LUFS 立体声校准、绝对/相对门限、
暂停/继续、环绕声权重与 LFE 排除、EBU 第 15～19 项类型的真峰值用例，
以及反相立体声频谱归一化。校准响度误差小于 0.1 LU；真峰值符合相关用例的
+0.2/−0.4 dB 容差。使用按规范合成的测试音，并未执行完整官方测试文件集。

2026-10-21 在 Luckfox ARM 板上，向专用虚拟端点输入音频验证了真实 PipeWire
读数、采样点未削波时的约 +3 dBTP 真峰值、TUI 暂停/复位、中文切换和 1×1 恢复。
60 秒 CLI 持续测试：

| 模式 | CPU（单核百分比） | 进程 RSS |
| --- | --- | --- |
| LUFS + 4 倍真峰值 | 7.0%～8.0% | 5584 KiB，稳定 |
| 再开启频谱 | 8.8%～9.4% | 5592 KiB，稳定 |

两组为独立运行，RSS 差异包含进程启动布局。
长时间 I 的分块存储会继续增长，上表不代表 24 小时资源上限测试。
配置维护板测覆盖正常导出/导入、所有子系统格式校验、过期预览、损坏和越界包、
真实交换后重命名/同步失败回滚、运行中引擎重载，以及服务器断开时的诊断包。
测试与最终安装记录见 [BOARD_VALIDATION](../tests/BOARD_VALIDATION.md)。
