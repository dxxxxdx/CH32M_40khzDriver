"""解析固件日志，将触发分析与紧随其后的完整扫频配对，不依赖Tk或串口。"""

from dataclasses import asdict, dataclass, field
from datetime import datetime
from pathlib import Path
import re
from zoneinfo import ZoneInfo


def timestamp():
    return datetime.now(ZoneInfo("Asia/Shanghai")).isoformat(timespec="milliseconds")


@dataclass(frozen=True)
class FirmwareConfig:
    timer_hz: int = 72_000_000
    center_arr: int = 1799
    arr_step: int = 2
    scan_count: int = 64
    threshold_ma: int = 60
    run_ms: int = 1500
    frame_ms: int = 15
    perturb_frames: int = 1
    offsets: tuple = (1, 2, -1, -2)

    @classmethod
    def from_project(cls, project):
        source = (Path(project) / "PowerLocker/PowerConfig.h").read_text(encoding="utf-8")

        def number(name, default):
            match = re.search(rf"^#define\s+{name}\s+\(?(-?\d+)[uUlL]*\)?\s*(?://.*)?$", source, re.M)
            return int(match[1]) if match else default

        return cls(center_arr=number("POWER_PWM_CENTER_ARR", 1799),
                   arr_step=number("POWER_PWM_ARR_STEP", 2),
                   scan_count=number("POWER_SCAN_POINT_COUNT", 64),
                   threshold_ma=number("IMPROVE_THRESHOLD", 60),
                   run_ms=number("POWER_RUN_DURATION_MS", 1500),
                   frame_ms=number("POWER_FRAME_PERIOD_MS", 15),
                   perturb_frames=number("POWER_PERTURB_FRAMES", 1),
                   offsets=tuple(number("POWER_PERTURB_" + name + "_STEP", default)
                                 for name, default in zip(("PLUS1", "PLUS2", "MINUS1", "MINUS2"),
                                                          (1, 2, -1, -2))))

    def frequency(self, step):
        period = self.center_arr - step * self.arr_step + 1
        return (self.timer_hz + period // 2) // period if period > 0 else 0


@dataclass
class Analysis:
    tick_ms: int
    base_step: int
    base_ma: int
    groups: list
    result: str
    frequencies: dict = field(default_factory=dict)
    no_improve_count: int | None = None
    confirm_count: int | None = None
    previous_rounds: list = field(default_factory=list)


@dataclass
class Scan:
    number: int
    started_at: str
    reason: str
    threshold_ma: int
    analysis: Analysis | None = None
    points: list = field(default_factory=list)
    expected_count: int = 64
    selected_hz: int | None = None
    status: str = "扫描中"
    ended_at: str | None = None
    notes: list = field(default_factory=list)
    csv_started: bool = False

    @property
    def peak(self):
        return max(self.points, key=lambda point: point[1]) if self.points else None

    def data_complete(self):
        return (len(self.points) == self.expected_count and
                all(a[0] < b[0] for a, b in zip(self.points, self.points[1:])))

    def to_dict(self):
        return asdict(self)


class LineFramer:
    """按字节拼接分包日志，容忍串口乱码；过长坏行只丢弃自身。"""

    def __init__(self, limit=8192):
        self.buffer = bytearray()
        self.limit = limit
        self.discarding = False

    def feed(self, chunk):
        self.buffer.extend(chunk)
        lines = []
        while b"\n" in self.buffer:
            line, _, remaining = self.buffer.partition(b"\n")
            self.buffer = bytearray(remaining)
            if not self.discarding and len(line) <= self.limit:
                lines.append(line.rstrip(b"\r").decode("utf-8", errors="replace"))
            self.discarding = False
        if len(self.buffer) > self.limit:
            self.buffer.clear()
            self.discarding = True
        return lines


class LogParser:
    ANALYSIS = re.compile(
        r"\[POWER\] analyze t=(\d{1,10}) base_step=(-?\d{1,10}) base=(-?\d{1,10})mA "
        r"probes=\[([^\]]+)\] result=(rescan|keep|move|retry)\b(?: step=-?\d+)?")
    SWITCH = re.compile(r"\[PWM\] switch t=\d{1,10} Hz=(?:start|\d+)->(\d{1,10}).*?step=(-?\d{1,10}) phase=(\S+)")
    ROW = re.compile(r"\s*(\d{1,8}),(-?\d{1,10})\s*")

    def __init__(self, config):
        self.config = config
        self.active = None
        self.sequence = 0
        self.candidate = None
        self.pending = None
        self.retry_rounds = []
        self.startup = False
        self.frequencies = {}
        self.telemetry = {"voltage": "—", "current": "—", "state": "等待日志", "fault": ""}

    def _finish(self, status, note=None):
        scan = self.active
        if scan is None:
            return []
        scan.status = status
        scan.ended_at = timestamp()
        if note:
            scan.notes.append(note)
        self.active = None
        return [("finished", scan)]

    def _start(self, csv_only=False):
        events = self._finish("中止", "收到下一次扫频，前一轮未收到结束标记")
        if self.pending is not None:
            analysis, threshold = self.pending
            reason = (f"连续{analysis.no_improve_count}轮差异不显著，触发重扫"
                      if analysis and analysis.no_improve_count else "扰动差异不显著，触发重扫")
        else:
            analysis, threshold = None, self.config.threshold_ma
            reason = "上电初扫" if self.startup else "触发信息缺失"
        self.pending = None
        self.candidate = None
        self.retry_rounds.clear()
        self.startup = False
        self.sequence += 1
        scan = Scan(self.sequence, timestamp(), reason, threshold, analysis,
                    expected_count=self.config.scan_count)
        if "重扫" in reason and analysis is None:
            scan.notes.append("收到重扫通知，但缺少本轮analyze日志，无法还原±1/±2步的值")
        if reason == "触发信息缺失":
            scan.notes.append("接入时未收到本轮触发信息，不能使用先前分析代替")
        if analysis and analysis.no_improve_count and len(analysis.previous_rounds) < analysis.no_improve_count - 1:
            scan.notes.append("固件已连续确认，但前一轮待确认分析缺失，不补造该轮数值")
        if csv_only:
            scan.notes.append("缺少scan start标记，从CSV头开始接收")
        self.active = scan
        return events + [("started", scan)]

    def feed(self, line):
        events = []
        if "[BOOT]" in line or re.search(r"\[POWER\] mode=(?:debug-tracking|tracking)\s*$", line):
            events += self._finish("中止", "设备重新启动")
            self.candidate = self.pending = None
            self.retry_rounds.clear()
            self.frequencies.clear()
            self.startup = True
            self.telemetry["fault"] = ""
            self.telemetry["state"] = "boot"

        switch = self.SWITCH.search(line)
        if switch:
            hz, step, phase = int(switch[1]), int(switch[2]), switch[3]
            self.frequencies[step] = hz
            if phase == "scan-best" and self.active is not None:
                self.active.selected_hz = hz

        if "[POWER] analyze" in line:
            # 无效或非rescan分析必须清除候选，不能沿用上一次触发值。
            self.candidate = None
            self.pending = None
            match = self.ANALYSIS.search(line)
            if match:
                try:
                    groups = [[int(value.strip()) for value in group.split(",")]
                              for group in match[4].split(";")]
                    if len(groups) != len(self.config.offsets) or any(not group for group in groups):
                        raise ValueError("扰动组数错误")
                    if any(not -(2**31) <= v < 2**31 for group in groups for v in group):
                        raise ValueError("扰动值超限")
                    current = Analysis(int(match[1]), int(match[2]), int(match[3]),
                                       groups, match[5], dict(self.frequencies))
                    confirmation = re.search(r"\bno_improve=(\d{1,3})/(\d{1,3})\b", line)
                    if confirmation:
                        count, required = int(confirmation[1]), int(confirmation[2])
                        if 0 <= count <= required <= 255 and required > 0:
                            current.no_improve_count, current.confirm_count = count, required
                    previous = self.retry_rounds[-1] if self.retry_rounds else None
                    cycle_ms = self.config.run_ms + self.config.frame_ms * self.config.perturb_frames * len(self.config.offsets)
                    consecutive = (previous is not None and current.no_improve_count is not None and
                                   previous.no_improve_count is not None and
                                   current.no_improve_count == previous.no_improve_count + 1 and
                                   current.confirm_count == previous.confirm_count and
                                   current.base_step == previous.base_step and
                                   0 < ((current.tick_ms - previous.tick_ms) & 0xFFFFFFFF) <= cycle_ms * 2)
                    if not consecutive:
                        self.retry_rounds.clear()
                    if current.result == "retry" and current.no_improve_count:
                        self.retry_rounds.append(current)
                    elif current.result == "rescan":
                        current.previous_rounds = list(self.retry_rounds)
                        self.candidate = current
                        self.retry_rounds.clear()
                    else:
                        self.retry_rounds.clear()
                except ValueError:
                    self.retry_rounds.clear()
            else:
                self.retry_rounds.clear()

        if "[POWER] rescan:" in line:
            match = re.search(r"<=\s*(\d{1,10})mA", line)
            threshold = int(match[1]) if match else self.config.threshold_ma
            self.pending = (self.candidate, threshold)
            self.candidate = None
        if "[POWER] scan start" in line:
            self.telemetry["state"] = "scan"
            events += self._start()

        if "[SCAN] Hz,mA" in line:
            self.telemetry["state"] = "scan"
            if self.active is None or self.active.csv_started:
                events += self._start(csv_only=True)
            self.active.csv_started = True
            events.append(("updated", self.active))
        elif "[SCAN] end" in line:
            if self.active is not None and self.active.csv_started:
                if self.active.data_complete():
                    events += self._finish("完成")
                else:
                    events += self._finish("数据不完整", "点数或频率顺序异常，不作为完整曲线")
        elif self.active is not None and self.active.csv_started:
            match = self.ROW.fullmatch(line)
            if match:
                hz, ma = int(match[1]), int(match[2])
                if 0 < hz <= 10_000_000 and -(2**31) <= ma < 2**31 and len(self.active.points) < 512:
                    self.active.points.append((hz, ma))
                    events.append(("updated", self.active))

        match = re.search(r"\[VBUS\]\s+(\d{1,10})\s*mV", line)
        if match:
            self.telemetry["voltage"] = f"{int(match[1]) / 1000:.3f} V"
        match = re.search(r"\[CURRENT\]\s+(-?\d+)\s*mA", line)
        if match:
            self.telemetry["current"] = f"{match[1]} mA"
        match = re.search(r"\bstate=(\S+)", line)
        if match:
            self.telemetry["state"] = match[1]
        if "[POWER] tracking start Hz=" in line:
            self.telemetry["state"] = "track"
        if "[FAULT]" in line or "[POWER] stopped" in line:
            self.telemetry["fault"] = line[line.find("["):]
            self.telemetry["state"] = "stopped"
            events += self._finish("中止", self.telemetry["fault"])
        return events

    def close(self, reason="连接已结束，未收到完整扫频结果"):
        self.candidate = self.pending = None
        self.retry_rounds.clear()
        return self._finish("中止", reason)
