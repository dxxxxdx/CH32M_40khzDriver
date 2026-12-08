# 扫频观察器（Tk）

默认从 `/dev/ttyACM0` 以115200、8N1接收固件日志，不向板子发送命令。Tk窗口实时显示每轮扫频的触发原因与结果，每次扫频自动生成一张PNG。

在工程根目录运行：

```bash
python3 tools/power_monitor/power_monitor.py
```

需要Python 3.10或更新版本、Tk、Matplotlib和pySerial。当前开发机已具备这些依赖；其他环境可使用：

```bash
python3 -m venv tools/power_monitor/.venv
tools/power_monitor/.venv/bin/pip install -r tools/power_monitor/requirements.txt
tools/power_monitor/.venv/bin/python tools/power_monitor/power_monitor.py
```

Tk由系统提供，Debian/Ubuntu缺少时安装 `python3-tk`。串口需要当前用户有读取权限。接收前关闭CuteCom等占用同一串口的程序，避免多个读取者分走日志。

## 界面与暂停

- 左图：重扫前的运行基准、−2/−1/+1/+2步电流、相对基准的差值，以及基准±门槛的色带。连续两轮确认时，上下分图分别显示“首次无改善、继续运行”及“再次无改善、触发全扫”，每轮使用各自的基准。
- 右图：随后发生的完整扫频曲线、最大采样点和固件选定频率。负电流原样保留。
- 左侧历史列表：可选择本次连接中最近200轮记录；更早记录仍保存在磁盘。
- **暂停显示**：仅冻结图形，串口继续接收、解析、保存原始日志和自动生成图片。恢复后跳到最新一轮。
- **保存当前图**：导出屏幕正在查看的快照，暂停时也与冻结画面一致。
- **回放日志**：断开串口后选择 `.log` 或 `.txt`，使用相同解析与存图逻辑。

状态栏显示累计接收量和上次更新距今时间。已连接但显示“等待数据”时，串口已打开，板子尚未发来新字节；板子断电、暂停或尚未接通TX时会出现这种状态。

## 自动生成的文件

默认写入脚本同目录的 `captures/`，每次连接或回放创建独立会话目录：

```text
captures/serial_日期_时间/
  session.json            串口及本次读取的固件配置
  serial.log              接收到的原始字节，不丢弃乱码
  scans/scan_0001.png      同一张图中的触发原因与扫频结果
  scans/scan_0001.csv      本轮实际收到的Hz,mA数据
  scans/scan_0001.json     原因、扰动值、门槛、结果及完整性标记
```

开始扫频时先存原因图，右侧标记等待结果；收到 `[SCAN] end` 后更新同名图片，不为同一次扫频生成多张图。扫频因故障、重启或断开而中止时，图片会明确显示中止及实际收到的点数，不把残缺曲线当成完整扫描。

```bash
# 更换端口或保存目录
python3 tools/power_monitor/power_monitor.py --port /dev/ttyACM1 --baud 115200 --output /tmp/power-captures

# 回放已有日志；或只打开窗口，不自动连接
python3 tools/power_monitor/power_monitor.py --replay /home/dxxdx/cutecom.log
python3 tools/power_monitor/power_monitor.py --no-connect
```

## 触发原因如何配对

固件默认连续两轮无明显差异才全扫。首次分析记录 `result=retry step=... no_improve=1/2`，上位机暂存这轮，不把它当作新扫频；下一轮 `result=rescan no_improve=2/2` 才与紧接着的rescan、scan start及CSV关联，并把前一次确认记录放在同一张图里。keep/move或重启会清除待确认历史；轮次计数、运行步数或时间间隔不连续时，也不拼接旧记录。若缺少前一次确认日志，只显示已收到的本轮数据并提示缺失，不伪造。

上电首次扫描显示“上电初扫”；触发信息缺失或中途接入显示未知原因。支持当前每点1帧，也兼容旧日志中每点3帧以及没有no_improve字段的直接重扫记录。

门槛优先读取该次 `rescan` 日志中的数值。默认点数、步进和备用门槛在每次连接时读取项目 `PowerLocker/PowerConfig.h`。频率优先采用本轮收到的PWM切频日志，否则按72MHz计数时钟及项目ARR步进计算。若修改定时器时钟，还需同步 `protocol.py` 的 `FirmwareConfig.timer_hz`。

固件应启用 `POWER_DEBUG_SCAN_ONLY=1` 以输出完整曲线，并启用 `POWER_LOG_ANALYSIS=1` 以提供重扫前的四点值。逐点扫描日志可以继续关闭。若只收到重扫通知却没有分析日志，图中会保留“原因数据缺失”的提示。

上位机测试不连接真实设备：

```bash
python3 -m unittest discover -s tools/power_monitor/tests -v
```

实现参考：[pySerial串口接口](https://pyserial.readthedocs.io/en/latest/pyserial_api.html)、[Matplotlib嵌入Tk](https://matplotlib.org/stable/gallery/user_interfaces/embedding_in_tk_sgskip.html)。
