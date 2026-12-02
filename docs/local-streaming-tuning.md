# PS5 → Mac 局域网串流调优

2026-11-22，本机 Apple M4 Pro。PS5 千兆有线，Mac Wi-Fi 6，同一局域网。

## 当前调测方案（后文保留历史记录）

| 项目 | 值 |
| --- | --- |
| 本地 PS5 | 1920×1080，60fps，H.265 SDR |
| 请求码率 | 40,000 Kbps；本轮测试所选上限 |
| 解码 | Auto，实测选择 VideoToolbox |
| 渲染 | Vulkan / HighQuality（预设2）；关闭Vulkan Deferred Swap |
| 末尾FPS | 抗压缩噪声的内容更新估计“≈ FPS”，完整一秒窗口 |
| 帧调度 | 保留默认 direct frame mapping，单 pending frame；不启用 frame mixer |
| VideoToolbox 帧 | 默认使用原transfer；CPU只读映射保留为实验选项，默认关闭 |

初步1080p60 / 15Mbps基线曾得到用户“清晰流畅，没有明显卡顿”反馈；后续用户反馈压缩感，20Mbps在关闭后台无线活动前也未改善。20Mbps曾作为画质候选，未通过主观画质验收；当时实际配置为72Mbps；后续对照与当前选择见末节。已有720p30 / 55Mbps持久配置先改为1080p60 / 15Mbps，再试20Mbps；未修改远程 PS5、PS4、路由器或主机设置。原四个配置值备份在 `build-macos-zh/evidence/quality-tuning/settings-before.json`。

Wi-Fi 快照：802.11ax，5GHz，频道48，160MHz；RSSI −53dBm、噪声 −92dBm、信噪比39dB；发送协商速率1441–1921Mbps。协商速率及路由器标称2800Mbps都不是有效接收吞吐，也不能排除突发干扰。

## 借鉴与边界

- [Moonlight Qt pacer](https://github.com/moonlight-stream/moonlight-qt/blob/master/app/streaming/video/ffmpeg-renderers/pacer/pacer.cpp)：限制排队和解码表面占用，及时丢弃过期帧。本项目已使用单 pending frame，保留此策略，不盲目增大缓冲或打开补帧。
- [Moonlight 硬解文档](https://github.com/moonlight-stream/moonlight-docs/wiki/Fixing-Hardware-Decoding-Problems)：macOS 使用 VideoToolbox。优化应检查实际像素路径，不能把“硬解”“direct frame mapping”当作 GPU 零拷贝的证明。
- [Steam 网络调优](https://help.steampowered.com/en/faqs/view/3E3D-BE6B-787D-A5D2)：结合性能指标逐步选择带宽。早期20Mbps试验仍有突发传输错误，未仅凭标称带宽升档；后续实际配置已变为72Mbps，保留并进行真实运动场景验收。
- [Sunshine 配置](https://docs.lizardbyte.dev/projects/sunshine/master/md_docs_2configuration.html)：编码码率、FEC和编码器质量是发送端能力。PS5不开放相同控制，不能照搬Sunshine的FEC比例、AV1或编码器参数。

## 实现：减少一次 CPU 像素复制

原路径：VideoToolbox surface → `av_hwframe_transfer_data` 分配并复制软件像素 → libplacebo上传 → 呈现。

新路径：VideoToolbox surface → `av_hwframe_map(READ)` 映射软件平面 → 原libplacebo上传 → 呈现。

[FFmpeg VideoToolbox 实现](https://github.com/FFmpeg/FFmpeg/blob/master/libavutil/hwcontext_videotoolbox.c)中，transfer本身先映射再复制。映射由FFmpeg保留并锁定源surface，最后一个AVFrame引用释放时解锁；libplacebo的异步上传持有自己的AVFrame引用。此改动减少CPU像素复制，**仍有GPU上传，不是原生Metal零拷贝**。

实现仅限macOS VideoToolbox、NV12/P010，有尺寸/stride检查；必须显式设置`CHIAKI_VT_CPU_MAPPING=1`，且已有`use_zero_copy`设置开启才尝试。映射失败保留原输入，当前会话退回transfer，下次会话重试。关闭零拷贝设置也会使用原路径。没有修改传输协议、FEC、丢包反馈上限或自适应码率算法。

## 验证与证据

- 主程序Release构建成功；既有核心测试125/125通过。
- 独立静态评审检查引用、属性、异步上传、回退与会话重置，未发现阻断问题。
- 专用测试直接调用生产helper，创建真实VideoToolbox硬件帧；验证NV12/P010逐行像素、SDR/HDR属性及引用存活，并经实际MoltenVK/libplacebo上传、blit到可读纹理、读回逐像素比较。
- 微基准只比较map/transfer调用；不含调用方AVFrame分配/释放，不是GPU呈现或端到端延迟。生成的硬件帧不是PS5解码流。
- 测试入口：`test/gui/videotoolbox-mapping`。运行时需让Vulkan loader找到MoltenVK ICD，例如设置`VK_DRIVER_FILES=/Applications/chiaki-ng.app/Contents/Resources/vulkan/icd.d/MoltenVK_icd.json`。设备不可用返回77；不得把跳过当通过。
- 本地证据：`build-macos-zh/evidence/quality-tuning/`。

实验版本于02:30安装到`/Applications/chiaki-ng.app`，安装版和候选可执行文件SHA256均为`ffd66068ea182bdd3b75da0f7a3055010d155ce243dbabe5b53a79a6bc79b0e5`，签名校验通过。原应用完整备份在`build-macos-zh/quality-backup/chiaki-ng.app`。新会话日志确认1920×1080和`Mapping VideoToolbox CPU planes for presentation (GPU upload retained)`，即实际使用了映射路径。

最终专用测试退出码0，两种格式的GPU纹理读回一致，释放调用方所有映射引用后libplacebo保留帧仍有效。修正测试fixture的借用指针释放、HDR side data构造、跳过状态及平面形状断言后，最终专用测试仍全部通过，P010 mastering-display/content-light均存在。该轮微基准均值NV12 map/transfer为0.753/65.097µs，P010为1.087/163.233µs；先前运行耗时更高，受缓存和系统负载影响，不能据此计算整段串流提速倍数。

优化前独立三分钟活跃窗口（02:19:40–02:22:41）：20次FEC失败、13次恢复、20个无法完成帧，37次重排超时，0次解码缓冲丢帧；CPU样本33.7–129%（100%约一个逻辑核），RSS387–395MiB。30秒进程接收流量约6.67Mbps，包含协议/FEC/音频，不是视频码率。

不同会话的场景和时间长度不同，不据此声称丢帧已改善。日志仅在丢包反馈被截断时打印部分丢包样本，不能当全程平均。仍需同场景长时间串流、窗口隐藏/恢复、重连验证解码surface长期持有的影响；客户端优化不能保证消除Wi-Fi突发丢包。

## 真实体验否决默认开启

用户反馈映射实验版本的流畅度没有明显变化，画面细节更糊、有压缩感。同期进程总RX约4.23–4.51Mbps，低于前一基线窗口6.67Mbps，且FEC失败和解码缓冲丢帧更多。场景和网络未严格控制，不能断言映射是原因，但微基准收益不足以作为默认开启依据。已把映射改为显式实验选项，默认恢复原transfer；保留15Mbps用于只改变显示路径的对照。

恢复版本SHA256：`153af065733cf262029c06ad3e6a7a172d12d7e60fa73fa116ef501af2a93635`。安装签名校验通过，并以`CHIAKI_VT_CPU_MAPPING=0`重连。恢复默认功能使用新构建，因此包含工作区其他同期更新；未用旧备份覆盖这些更新。

## 20Mbps画质档与链路实测

在恢复transfer后独立测试本地请求20,000Kbps。普通日志新增CONNECTIONQUALITY反馈及measured bitrate，约每秒一对；measured bitrate是平均接收视频帧大小乘请求FPS，不是按墙钟测得的链路吞吐。反馈rtt/loss的协议单位未核实，保留raw值。

并行60次、0.2秒间隔ICMP测试：PS5 RTT min/avg/max=2.368/14.239/92.928ms，路由器=2.670/13.256/93.396ms；两者均9次超过20ms、无ICMP丢包。它支持“到路由器这一段也存在短时延迟抖动”，不证明UDP不丢包，也不直接定位到具体后台服务。原始记录见证据目录ps5-ping.txt与gateway-ping.txt。

[Moonlight官方FAQ](https://github.com/moonlight-stream/moonlight-docs/wiki/Frequently-Asked-Questions#why-do-i-see-periodic-stutters-on-macos-when-streaming-over-wifi)建议排查macOS AirDrop/定位后台Wi-Fi扫描。后续可做暂停相关功能或Mac临时有线的对照；本轮未关闭系统定位、AirDrop、Handoff或网络接口。

用户确认关闭AirDrop接收并停止Sidecar/无线镜像（若使用）后，同样60次ICMP短测：路由器min/avg/max=2.604/4.316/16.733ms，0次超过20ms；PS5=2.396/4.538/23.372ms，1次超过20ms。两者无ICMP丢包。短测延迟明显收敛，但背景活动及场景未完全控制，不能把它当成某单一服务的因果证明。

最终安装的诊断版本SHA256为`cd15ab7d494843a2717e49e588e6ccd252580982a58f78e8d29eda001d94766a`；仍使用原transfer，低CPU拷贝实验默认关闭。该轮保留20Mbps候选用于后台无线活动关闭后的画质验证，未获得同运动场景的主观改善确认；本轮当前配置见后文。

后台无线活动关闭后的独立两分钟：0次FEC失败/未完成帧、2次解码缓冲丢帧、2次重排/7跳包。但视频码率估算均值仅0.901Mbps（前窗8.222Mbps），负载明显不同，不能据此证明运动画质恢复。子代理该轮观测已结束，后续需要相同高运动场景才能作有效画质验收。

## 统计口径修正（后续核查）

本轮开始时实际配置已变为72Mbps、HighQualityAdvancedSpatial。最近两分钟目标69.902Mbps、无FEC失败/解码丢帧，但场景负载波动，不能证明持续满码率容量。保留这些设置，不自动提高码率。

原HUD的queueDepthAverage来自libplacebo时间队列，pendingFrameAge来自非直通pending队列。默认direct-frame路径绕过两者，长期0不代表真正零延迟；原pending值还按整数毫秒显示。旧droppedFrames是每秒窗口值，不能当累计丢帧。

新指标：

| 指标 | 测量边界 |
| --- | --- |
| 视频Mbps | 按实际单调时间窗口计算的成功重建视频帧字节，不包含音频、FEC冗余、协议头，不再用平均帧大小乘请求FPS推算 |
| 目标Mbps | PS5反馈的target_bitrate，按现场值与请求码率量级解释为bit/s；不是实收码率 |
| 到达fps | 硬解及软件帧准备完成后、进入GUI的帧到达率，两秒滚动；不是屏幕呈现fps |
| 本地等待ms | 帧准备完成、投递GUI前，到渲染线程取走这帧；两秒滚动平均，不含编码、网络、解码、GPU执行、屏幕扫描 |
| 输入提交ms | 最新一次反馈状态更新入口到成功UDP发送调用返回；不含此前手柄蓝牙/USB及SDL轮询等待，也不含网络、主机处理与回传画面 |
| 丢包率 | 最近60秒内200ms采样的实际丢包率平均值；启动不足60秒时按已有样本计算 |
| 丢弃/丢失 | 最近60秒内管线丢弃帧/接收端丢失帧；分别按250ms/200ms采样累计计数的增量，旧样本自动过期，重连清空；CLI仍保留会话累计计数 |

无样本或过期显示—；实测有效0仍可显示0。直通待处理槽为0/1，与等待时间不同。HUD最多4Hz刷新，减少GUI线程反复更新文本，与手柄事件处理争抢时间。普通日志每5秒输出实际视频Mbps、完成帧率和本地输入提交耗时；-1表示不可用。

手柄采样仍为4ms，改为Qt::PreciseTimer；反馈发送线程本已事件唤醒，不盲加速。修复Takion忽略UDP发送失败返回值的问题，输入统计排除失败、保活、历史重发。按键press/release事件保留；状态合并仍按原协议处理。

真实物理按键到主机收到/游戏响应的延迟需要主机确认或高帧率摄影等外部测量。这里没有将本地提交时间、未知单位q.rtt或RTT/2冒充该指标。性能收益需在同运动场景下测量，不能保证提高码率而所有延迟/丢帧绝不增加。

本轮修正版主程序构建通过；核心测试132/132、帧统计测试9/9通过；翻译检查通过734条桌面翻译及657条静态UI字符串覆盖。候选包签名校验通过，SHA256为`2293653b3da19b47b46b5ebc7bc1b11110488cd53841946d8a19cb56db9060de`；此处仅记录候选完成，安装与实机验收另记。

修正版于03:14安装并重连；安装文件SHA256与候选一致，严格签名校验通过。安装前完整备份位于`build-macos-zh/metrics-backup/20261122-031414/chiaki-ng.app`。现场日志`chiaki_session_2026-11-22_03-14-25-088088.log`已出现非零本地提交样本（约0.03–0.04ms），无新输入时显示不可用；这不是物理按键到PS5的耗时。启动阶段出现1次FEC失败，后续独立观察另记。

安装后独立观察03:14:56–03:16:56：低负载3个样本平均0.177Mbps；运动指令后的21个样本实际视频均22.482、峰值38.262Mbps，成功完成帧率均59.61、最低56.63fps。目标从67.255降至62.965Mbps。窗口出现12次FEC失败/12未完成帧、7次重排超时/63跳包、0解码缓冲丢帧；失败集中于03:15:40、03:15:45和03:15:56–57三簇。启动期另1次失败不计入窗口。CPU均28.58%，RSS404.3–411.3MiB；本地输入提交0.015–0.062ms。此证据否决72Mbps档已满足稳定性要求，不能据此断言码率是突发丢包的唯一原因。准备50Mbps请求上限同场景对照；其他设置不变。原始证据：`build-macos-zh/evidence/quality-tuning/metrics-fixed-2min.jsonl`。

## 50Mbps同场景候选测试

用户确认退出后，于03:20仅将本地PS5请求码率72000改为50000Kbps，1080p60/H.265/HighQualityAdvancedSpatial/原transfer不变，重连成功。白名单旧设置保存在`build-macos-zh/evidence/quality-tuning/50mbps-settings-before.json`。

独立观察03:20:41.764–03:23:41.803。运动指令后较高负载段03:20:43–03:21:55共15个5秒采样：实收视频均19.008、峰29.796Mbps，完成帧率均59.725、最低58.84fps；本地输入提交均0.0409、范围0.019–0.094ms。此前72Mbps运动段21样本对应22.482/38.262Mbps、59.614/56.63fps、输入均0.0403ms。采样数量、场景和时长不同，不能据此计算严格改善比例，也没有测到可确认的输入延迟改善。

全3分钟窗口2次FEC失败/2未完成帧（03:21:27.791、03:21:36.789）、3重排超时/42跳包、0解码缓冲丢帧。03:22:00之后20样本为低负载，视频均0.602Mbps，未用于运动均值。启动首30秒另有5次FEC失败及2解码缓冲丢帧，不应从整个会话质量结论中忽略。CPU均32.33%，RSS400.4–439.2MiB。

同时每秒一次、各120次ICMP：路由器RTT min/avg/p95/max=2.693/5.599/11.504/17.339ms；PS5=2.465/6.285/12.623/19.847ms。均无ICMP丢包及>20ms样本。该指标不代表视频UDP不丢包，也不是端到端按键响应延迟。

当前保留50Mbps作为稳定性候选，未达到零丢帧验收，尚未获得本轮主观画质、跟手感及HUD本地等待范围反馈。不能声称最佳默认值已经确定。独立观察已结束；证据：`metrics-50mbps-3min.jsonl`、`metrics-50mbps-3min-summary.json`、`50mbps-network-summary.json`（均在`build-macos-zh/evidence/quality-tuning/`）。


## CLI 实时调测接口（2026-11-22）

新增 `scripts/runtime-control.py`，通过同用户 Unix socket 向正在运行的 GUI 发送一行 JSON 请求。默认关闭；启动时用 `--runtime-control /absolute/path.sock` 或 `CHIAKI_RUNTIME_CONTROL` 指定路径。建议置于权限 0700 的个人目录，socket 本身仅当前用户可访问。已有路径一律拒绝，不自动删除别的进程或崩溃遗留 socket。每连接最多 16 KiB、3 秒、同时 8 个客户端，不监听网络端口。

本机启动方式（已有进程须先正常退出，开启接口只需在启动时设置一次）：

```sh
mkdir -p "$HOME/Library/Application Support/Chiaki/runtime"
chmod 700 "$HOME/Library/Application Support/Chiaki/runtime"
/Applications/chiaki-ng.app/Contents/MacOS/chiaki --runtime-control "$HOME/Library/Application Support/Chiaki/runtime/control.sock"
```

以下命令在仓库根目录执行：

```sh
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" status
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" apply '{"bitrate_kbps":40000}'
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" apply '{"video_preset":2,"audio_volume":128}'
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" reconnect
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" stop
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" connect 0
```

- `bitrate_kbps`：本地 PS5 请求上限，整数 5000–100000；保存到当前配置，已有会话自动短暂重连，PID 不变。没有串流时保存供下次连接使用。远程 PSN/PS4 活跃会话拒绝此参数。
- `video_preset`：0 Fast、1 Default、2 HQ、3 Spatial、4 Advanced Spatial、5 Custom；立即更新窗口和持久设置。
- `audio_volume`：0–128，立即生效，重连保留。
- `vulkan_deferred_swap`：布尔值，实时切换已有Vulkan异步交换路径；用于对照GUI/渲染线程等待。
- `frame_driven_presentation` 接受布尔值，实时切换，新值在进程退出时失效。macOS 默认开启。它仅在直通帧队列、Vulkan IMMEDIATE、异步交换关闭且有新视频帧时跳过软件节流。
- `overlap_content_sampling` 接受布尔值，实时切换，新值在进程退出时失效。macOS 默认开启。在上述直接呈现路径，先提交图像，再准备内容统计所需的亮度签名，最后在交换调用返回后更新统计。
- `gpu_pass_timing` 接受布尔值，实时切换，重启后关闭。开启后，`status.gpu_pass_profile` 每秒提供一次 Vulkan GPU 时间戳统计，同时报告实际使用的放大器、输出区域及暗部提亮值。每个 pass 的均值来自 libplacebo 最近最多 256 个时间戳样本。零样本代表没有有效时间，统计时应排除。
- `spatial_static_offsets` 接受布尔值，实时切换，并保存到当前配置。该选项作用于 Vulkan Spatial 的 FSRCNNX8。卷积权重、纹理过滤器和输出设置不变，内部纹理采样改用整数偏移。
- `controller`：仅测试右摇杆，`{"right_x":16000,"right_y":0,"duration_ms":1500}`，轴范围 ±32767、持续 1–2000ms，到期/停止时归零；不修改真实手柄或键盘状态。用于同位置转镜头运动负载。
- 整批参数先校验再修改；未知参数、非整数、越界、重复重连返回 `ok:false`，CLI 非零退出。
- 重连等待旧会话完整析构后再创建；`stop`、关闭窗口及连接其他主机会取消待执行重连，15秒停止超时也取消。

`status` 区分 `configured_bitrate_kbps`（持久设置）、`active_request`（本会话握手申请）、`target_video_mbps`（主机反馈）与 `received_video_mbps`（实际完成视频帧吞吐）。`effect:reconnecting` 仅表示请求已受理，须轮询 `connected=true`、目标 `active_request`、新的 `session_generation` 才确认成功；失败见 `last_error`。无样本为 null。接口不返回主机注册密钥或 PSN token。采样指标沿用上文测量边界，不代表端到端延迟。

启用直通帧队列时，`status.direct_presentation` 提供本次会话的累计计数。`overwritten_frames` 统计实际收到但尚未取走就被覆盖的帧。`presented_frames` 统计成功提交并完成同步交换调用的新帧，`frame_driven_frames` 是其中跳过软件节流的子集。`pacing_us`、`submit_us` 和 `swap_us` 仅汇总上述成功的同步路径，以 CPU 单调时钟计时。比较时用相邻样本的差值，并按窗口暴露状态筛选。

码率在 `stream_connection_send_big()` 的 `launch_spec.bw_kbps_sent` 中握手发送，现有实现没有经过 PS5 验证的无断流码率 setter。protobuf 中未使用的 DEBUG/BITRATE 字段不能作为支持证据。本接口不伪造丢包反馈，保留主机正常自适应。

接口版本安装 SHA256：`64208faeaf1c1f367c5aa5398c4438cc3c73d9b68fceb718e3ed01f9947df1e5`，严格签名校验通过；完整原应用备份 `build-macos-zh/runtime-backup/20261122-033710/chiaki-ng.app`。核心测试132/132、传输Qt测试5项、CLI Python测试5项通过。主程序构建、翻译检查及新增路径独立源码复审通过。

实机接口验收：PID 17191，50→40Mbps 约10秒内恢复，generation 1→2；预设与音量实时修改保持同一generation；混合无效参数不造成部分写入，重复重连被拒绝。证据 `build-macos-zh/evidence/runtime-tuning/cli-acceptance.json`。后续码率比较结果另记。


### 增量日志与震动诊断

同一 CLI 新增以下命令，均不需要重启进程或重连串流：

```sh
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" logs --topic haptics --limit 100
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" diagnostics --seconds 60
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" logs --follow --topic all --seconds 60
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" mark both-click/start-shop
python3 scripts/runtime-control.py --socket "$HOME/Library/Application Support/Chiaki/runtime/control.sock" diagnostics --seconds 0
```

`logs` 支持 `--cursor` 增量游标、`--min-level` 级别过滤、`--topic all|haptics|network|session|video` 和实时跟随。每条记录包含序号、UTC时间、单调时间及PID；串流重连继续同一游标，进程更换会报告reset。内存环最多2048条、序列化内容最多2MiB；覆盖或分页明确报告gap/truncated，不把丢失记录伪装成完整历史。CLI非跟随查询还输出下一次游标。若需长期保存，可以将跟随输出重定向到JSONL文件。默认仅保留已有脱敏日志；即使文件日志关闭脱敏，CLI环仍独立脱敏。

`diagnostics --seconds 1..120` 临时开启详细震动事件，到期自动停止；0立即关闭，不改变任何震动算法或强度。包含完整左右扳机type/10字节数值数组、接收序号、GUI排队时间、SDL提交返回值、每秒收到的波形峰值，以及蓝牙PCM成功写入数/速率、发送间隔均值/最大值、队列溢出/欠载帧数。HID/SDL返回成功只表示调用被接受，不证明手柄实际执行，更不能据此宣称异响消除。没有采集原始音频波形、设备序列号或凭据。

`mark` 使用短小写动作标签（如 `both-click/start-shop`），拒绝任意文本、控制字符和复杂标识；marker归session分类，需要同时对照动作与震动时使用 `--topic all`。

本轮读取了“排查并修复手柄 HD 震动”聊天的最新记录：用户双侧扳机异常拍打；进入商店购买菜单时右扳机切换0x26，左扳机0x21，PCM发送曾从约47/s下降到33/s。它们是待验证关联，不是已证实根因。新的诊断补足旧日志每秒省略触发器事件、长hex参数被脱敏掉的盲点。

### 自动对照的统计边界修正

新增 `scripts/runtime-sweep.py`，固定右摇杆运动、每轮独立串流、预热/稳定期分开记录，采集每秒JSONL、CPU/RSS、日志错误与计数。PID/代际变化或连接失败立即终止；finally归零，客户端消失时输入租约自行到期。

原HUD累计丢弃包含接收/解码传入的frames_lost和本地渲染discard，因此CLI改名 `pipeline_dropped_frames`，不能当纯本地或纯网络丢帧。`frame_arrival_fps` 是短期到达间隔速率，突发交付可超过60；初版CLI曾暴露 `presented_fps`（呈现调用计数，重复旧帧也会计数，不是内容变化或物理扫描），修正版改用后文的 `content_fps`；同时提供 `window_visible/window_exposed`。窗口不可见的pending覆盖不能用于比较码率稳定性。自动测试优先使用实际视频完成帧率与精确FEC/未完成帧/解码丢帧日志；null不能按0处理。

首轮 `sweep-a` 在50Mbps测试中出现大量丢包/解码丢帧，随后用户手动退出程序，只有不完整窗口；该轮不用于选定最优参数。用户确认日志版本安装后可继续自动对照。


日志版安装 SHA256：`9a8d302ae4e67bc89f497d60fcf0117ba7e885e507fd9c8c3e48fd6c14a04496`。独立复审的凭据转储问题已修：runtime ring在所有级别拒绝原始hex dump、JSON/数组和敏感标签消息，改为固定redacted提示；结构化trigger byte数组单独保留。Qt日志测试11项、CLI测试9项、采样脚本测试12项通过。

日志实机验收 PID28061：成功捕获trigger_received/dispatch/submission、haptics_received_stats与bluetooth_pcm_stats；10字节左右参数完整，15秒详细模式自动过期，marker增量游标和请求上限通过。短窗蓝牙PCM约46.9–47.0次/秒，示例最大间隔约24.6ms、无写失败；这不是异响根因或修复结论。证据 `build-macos-zh/evidence/runtime-tuning/log-acceptance.json`。


### 渲染预设的原地热切换对照

同一进程、同一串流先按4→2→0→2→4切换，每档16秒，剔除前三秒和不可见窗口样本。有效呈现调用速率均值依次为41.92、60.00、60.00、59.92、41.46fps；同期接收仍约60fps。两次回到4都复现下降，支持当前显示尺寸下AdvancedSpatial的本地渲染成本是瓶颈。预设4在较大放大比使用FSRCNNX 16，预设3使用FSRCNNX 8，预设2使用HQ基础渲染。

随后3→2→3的短测有窗口遮挡/恢复干扰，不能用整体均值比较；可见状态下3能够接近60fps，但没有证明其运动画质收益或持续余量。因此本轮以预设2作为稳定基线再比较码率，不把预设编号更大等同更适合本机。原始证据：`render-presets.jsonl`、`render-presets-summary.json`、`render-spatial.json`。


### 内容变化FPS修正（用户验收要求）

原HUD末尾的FPS统计每次成功呈现调用，旧视频帧被重复绘制也会增加，因此接收60fps、HUD60fps仍可能伴随大量pending覆盖。它不能证明每秒显示了60份新内容。高速0→2→0对照中，每档剔除前三秒后的36秒窗口，pipeline丢弃增量为672、580、649；降低到Fast没有解决这一现象。后续以内容变化指标验收，不再用旧呈现调用计数宣称流畅。

第一轮 `content_fps`（后续因压缩噪声误判被否决）比较成功呈现的视频源帧可见像素，排除stride填充；不同PTS但相同像素不增加计数，重复旧帧和单纯HUD刷新也不增加。用完整墙钟窗口统计变化次数，启动不足完整窗口显示不可用，停顿和逐像素相同的静止帧应降低读数。压缩噪声、色度或量化抖动也属于像素变化，因此视觉上静止不保证0，更不能据此反推出游戏引擎FPS。硬件像素不可读或启用混帧时不冒用传输/调用帧率。此指标仍是应用成功提交的内容变化，不是外部相机测得的物理屏幕扫描。


### 内容FPS第二轮验收：压缩噪声误判

第一版精确像素计数已于04:11重新构建、替换到系统Applications并重启，SHA256 `f6fd49544e3695fe02e001b7611a2dec831f2d2530e1b93e38d6effcbb791a66`；PID40933现场读数出现34–60，隐藏窗口降0。它修复了重复swap计数，但用户指出明显不足60的场景仍显示60，并明确要求关注压缩噪声。该轮**未通过用户内容FPS验收**，不能以数值已经变化替代验收。后续需识别近似重复帧，而不只比较精确字节。

临时选择HQ2、40Mbps、关闭Vulkan Deferred Swap。可见窗口关闭该设置时，内容计数多数57–60、45秒pending增量约63；重新开启后下降并增加pending覆盖。这是渲染调度对照，不是抗压缩噪声FPS已经正确的证明。自动旋转已在用户反馈后停止；新的诊断记录只保存数值差分，沿用限时details租约与增量日志。


压缩噪声数值探针版于04:23安装，SHA256 `1de1c4f3b1429deaf20fef8579dce7dc8eeba6ecc343abe35f1c6df00279cbbe`。HUD在分类器未验证前暂显示“—”。35秒实机采样均为可见窗口，共2114条成功呈现的数值差分，未保存画面。稳定快转第4–14秒597次呈现，低差异298、高差异299：16×16块均值差低簇0.03548–0.06950，高簇3.2666–11.4640；局部q99/max也完全分离。每两秒59–60次高差异事件、高低交替99.1–100%，支持该场景约30次内容更新，而非60。

简单log-kmeans在起转过渡第2–4秒会错误分成43.5次/秒，故最终识别需要分离与时序置信门限，不能任意将低差异全部计数或强行除二。数值证据：`content-probe-live.json`。诊断日志新增 `--topic video`；默认关闭全图探针，仅details租约下启用；1080p NV12短时探针约0.70ms，P010约1.15ms，因此诊断采样本身的性能成本也需计入。


用户进一步明确：不能把频繁显示“—”作为最终方案。最终估计器需用实测噪声包络启动，可信的双簇/节奏证据出现后自适应更新，同一会话保留最近可信噪声模型；不可信只降低诊断置信度，不退回传输FPS或固定30/60，也不让正常画面整窗消失。HUD用“≈ FPS”表示抗编码噪声后的内容更新估计。真正无法读取视频像素、未连接或启动未满完整窗口才保持不可用。


### 关闭异步交换后的高速码率对照

固定HQ2、Vulkan Deferred Swap=false、原transfer、1080p60/H.265，右摇杆32767，分别申请50/40Mbps，每轮独立串流、15秒预热、90秒稳定测量。两档稳定期均91个每秒样本、窗口全程可见。

| 请求上限 | 实收视频均值Mbps | 完成帧率均值 | FEC失败/未完成帧 | 解码缓冲丢帧 | pipeline累计增量 |
| --- | --- | --- | --- | --- | --- |
| 50Mbps | 12.297 | 59.931 | 1/1 | 0 | 584 |
| 40Mbps | 12.366 | 59.953 | 0/0 | 0 | 102 |

这些是顺序窗口，不能证明码率是所有差异的唯一原因；pipeline包含多个阶段丢弃。40Mbps在本场景没有吞吐劣势且错误更少，选作本轮配置，不继续仅为提高请求数字而升档。72Mbps历史高运动已失败，30Mbps此前最大旋转窗口也曾17次FEC失败，降低上限不能保证消除Wi-Fi突发。此轮采样处于抗噪FPS开发期间，`content_fps=null`是诊断版主动隐藏未验证算法，不代表0FPS。最终内容FPS实机验证另记。证据 `sweep-swap-off/{01_50000,02_40000}/`。


### 最终安装与当前内容FPS口径

2026-11-22 04:38重新构建、签名验证、替换 `/Applications/chiaki-ng.app` 并重启；最终可执行文件SHA256为 `b4988ffd627cbe0f3f912db7775fe51d95d2105cc06c8f8cd77cabde6d373dd0`，验收PID57533。当前持久配置40Mbps、HQ2、Vulkan Deferred Swap=false，其他仍1080p60/H.265/Auto VideoToolbox/原transfer。自动测试右摇杆已归零，详细诊断已关闭，应用继续运行。

最终 `content_fps` 与HUD末尾“≈ FPS”共用同一抗噪估计器：成功呈现后提取可见亮度的16×16块均值及块内水平/垂直空间特征，按最近两秒的稳健差异分组、局部特征和时序学习噪声包络；使用实测噪声边界启动，保留同会话已可信包络。重复同一surface不参与噪声训练，低差异簇还须落在合理的噪声幅度范围，避免把真实60帧的强弱变化交替误学为30。对上次接受变化的参考做累计比较，避免缓慢运动永久被吞掉。

计数始终是最近完整墙钟一秒内判定的内容更新次数；无更新/停顿降低数值，没有固定30/60输出，也没有回退到接收或swap速率。低置信度仅写诊断，正常可读视频持续输出估计；不足完整窗口、不可读像素或混帧模式才不可用。该估计基于亮度，纯色度变化、极细微运动与压缩噪声重叠仍有识别边界，不是游戏引擎或物理屏幕的精确帧计数。

最终验证：真实稳定旋转数值回放597/597窗口在28–32；合成24/30/45/60、30→60、真60强弱交替、零差异重复插入、±2静态噪声、局部/块内均值守恒位移、缓慢累计变化、停顿/reset/layout测试及ASan/UBSan通过。独立源码复审无阻断。新增空间特征的最终实机60秒：窗口全程可见、无null，连续运动片段为29–31；部分片段降0–13，同期实收视频曾降至约0.3Mbps。用户已恢复正常游玩，末次画面为驾驶场景，因此不把整个一分钟均值当作同场景旋转结果，也不宣称每次低读数都等于游戏引擎掉帧。该一分钟FEC失败、未完成帧、解码缓冲丢帧、重排超时均0。

正常估计路径微基准1080p NV12/P010约0.65/0.77ms，4K约2.60/3.27ms；后者开销不能忽略。详细数值探针另受0–120秒租约约束，默认关闭。证据：`content-final-live.json`、`chiaki-content-classifier-test.log`、`chiaki-content-classifier-sanitizer.log`、`chiaki-content-estimator-benchmark.log`，均在 `build-macos-zh/evidence/runtime-tuning/`。

本轮完成CLI调参、增量日志与当前场景参数选择；震动事件/蓝牙发送日志已经可实时读取，但没有据此宣称双侧扳机异响已修复。

### 21:45–21:55 直接呈现调度对照

重建并安装签名校验通过的 macOS 版本。直接映射的新视频帧在 Vulkan IMMEDIATE 且异步交换关闭时，收到帧即唤醒渲染，跳过提交前的软件节流。单帧待呈现槽和交换链同步继续工作。详细日志按阶段独立统计。核心测试 132/132 通过。

同一会话连续采集 600 秒，共 601 个样本，窗口全程暴露。固定 1080p60、H.265 SDR、40 Mbps 请求、Spatial 预设 3、异步交换关闭。前五分钟每 75 秒交替两次旧调度和新调度，后五分钟启用新调度。场景随游玩变化。

| 指标 | 旧调度 | 新调度 | 新调度连续观察 |
| --- | ---: | ---: | ---: |
| 待呈现覆盖次数/秒 | 2.19 | 0.43 | 1.77 |
| 本地等待 P95，ms | 8.89 | 6.38 | 7.95 |
| CPU 软件节流，ms/成功提交新帧 | 3.77 | 0.00 | 0.00 |
| CPU 交换调用，ms/成功提交新帧 | 9.52 | 11.71 | 14.48 |
| 新传输帧成功提交并交换，帧/秒 | 57.62 | 59.44 | 58.05 |

保留新调度。全程 FEC 失败 2 次，解码缓冲丢帧 0 次。软件节流和交换调用在提交前后分别计时，本地等待 P95 是状态滚动均值样本的分位值。画面细节与按键到屏幕延迟仍需同场景对照。证据位于 `build-macos-zh/evidence/runtime-tuning/round2-20261122-2140/`，前两段提前停止的采样已独立保存。

### 22:12–22:22 交换链等待复测

libplacebo 7.387.0 的 Vulkan 交换链深度为 1。应用在提交帧后调用 `pl_swapchain_swap_buffers`，该调用等待 GPU 命令完成，直到在途帧数低于深度。图像获取、拿锁、提交和等待分别计时。[libplacebo Vulkan 交换链实现](https://raw.githubusercontent.com/haasn/libplacebo/v7.387.0/src/vulkan/swapchain.c)

同一会话每 75 秒交替切换内容统计时机，共连续采集 600 秒。固定 1080p60、H.265 SDR、40 Mbps 请求、Spatial 预设 3、直接呈现、Vulkan IMMEDIATE，异步交换关闭。共 601 个样本，其中 535 个窗口暴露。切换预热和窗口未暴露时段均从对照统计中剔除。下表是成功同步呈现的新帧平均耗时。

| 阶段 | 串行，ms | 重叠，ms |
| --- | ---: | ---: |
| 获取交换链图像 | 0.017 | 0.036 |
| 获取交换调用外层锁 | 0.00018 | 0.00039 |
| 提交返回后、进入交换调用前准备亮度签名 | 0.00 | 0.77 |
| 交换调用 | 15.96 | 14.91 |
| 视频帧就绪至交换返回 | 24.55 | 25.10 |
| 交换返回至内容统计结束 | 0.82 | 0.11 |
| 视频帧就绪至内容统计结束 | 25.37 | 25.20 |

保留重叠路径。每帧约 0.71 ms 的统计工作移出了交换后的尾部，本轮整帧处理平均减少 0.17 ms。窗口暴露 218.0 秒串行、274.0 秒重叠，场景随游玩变化。交换返回的实测时间略高，按键到屏幕的延迟需外部测量。GPU 内部各渲染阶段的耗时留待分段验证。构建与签名校验通过，核心测试 132/132，新旧统计等价测试和抗噪分类器回放通过。证据位于 `build-macos-zh/evidence/runtime-tuning/round3-20261122-2210/`。

### 23:09–23:19 Spatial GPU 渲染分段

同一会话、1080p60 H.265 SDR、40 Mbps 请求、Spatial 预设 3、FSRCNNX8。渲染区域 3600×2025，暗部提亮 40，Vulkan IMMEDIATE，保留新帧驱动和 CPU 亮度统计重叠，异步交换关闭。每 75 秒切换一次内部卷积采样方式。采满 600 秒，601 个样本均显示窗口暴露。以下 GPU 时间为原路径各 pass 的滚动均值中位数。

| 最慢的 GPU pass | 耗时 |
| --- | ---: |
| EWA Lanczos Sharp 极坐标放大及色彩解码 | 2.81 ms |
| 第一遍去色带 | 2.61 ms |
| FSRCNNX 特征图 1 | 1.85 ms |

改动使用 `textureLodOffset` 对 FSRCNNX8 中间纹理采样。两个实机尺寸的确定性 GPU 读回分别比对 2916 万个通道，8 位和 16 位输出逐通道一致。只在离屏比对中关闭抖动，实机两组都保留 10 位抖动。两组均执行 20 个 pass，候选有 5 个 pass 缺少时间戳，GPU 合计不能跨组直接比较。

四组配对的帧就绪至交换返回均降低。去掉预热后，平均从 21.55 降到 20.80 ms，待呈现覆盖从 1.96 降到 1.39 次/秒，成功同步呈现的新传输帧从 57.89 增至 58.42 fps。场景随游玩变化。时钟边界起于视频帧准备完成，止于交换调用返回。证据位于 `build-macos-zh/evidence/runtime-tuning/round4-20261122/`。

已将整数偏移路径保存到当前配置。最终安装版本重启并重连后，状态接口读回 1080p60 H.265、40 Mbps、Spatial、3600×2025、暗部提亮 40，确认候选 FSRCNNX8 的 20 个 pass 均执行。读回后关闭临时 GPU 计时。核心测试 132/132 通过。
