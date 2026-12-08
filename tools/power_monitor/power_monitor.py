#!/usr/bin/env python3
"""CH32M扫频观察器：Tk界面、串口只读、原因/结果配对及每轮自动存图。"""

import argparse
from collections import OrderedDict
from copy import deepcopy
from datetime import datetime
import json
from pathlib import Path
from queue import Empty, SimpleQueue
import signal
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk
from zoneinfo import ZoneInfo

from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg, NavigationToolbar2Tk
from matplotlib.figure import Figure
from serial.tools import list_ports

from plotting import configure_fonts, draw_scan, export_scan
from protocol import FirmwareConfig, LineFramer, LogParser
from transport import Receiver


APP_DIR = Path(__file__).resolve().parent
PROJECT = APP_DIR.parents[1]


class Monitor:
    def __init__(self, root, args):
        self.root = root
        self.args = args
        self.config = FirmwareConfig.from_project(PROJECT)
        self.parser = LogParser(self.config)
        self.framer = LineFramer()
        self.messages = SimpleQueue()
        self.receiver = None
        self.generation = 0
        self.records = OrderedDict()
        self.pending_exports = OrderedDict()
        self.folder = None
        self.selected = None
        self.displayed_scan = None
        self.displayed_config = self.config
        self.paused = False
        self.following = True
        self.dirty = False
        self.last_draw = 0.0
        self.closing = False
        self.received_bytes = 0
        self.last_received = None
        self.connected_at = None
        self.after_id = None
        configure_fonts()
        self._build_ui()
        self._poll()
        if args.replay:
            root.after(200, lambda: self.connect(args.replay))
        elif not args.no_connect:
            root.after(200, self.connect)

    def _build_ui(self):
        self.root.title("CH32M · 扫频观察器")
        self.root.geometry("1480x900")
        self.root.minsize(1080, 700)
        self.root.configure(bg="#f8fafc")
        self.root.protocol("WM_DELETE_WINDOW", self.close)
        style = ttk.Style(self.root)
        style.theme_use("clam")
        style.configure("TFrame", background="#f8fafc")
        style.configure("TLabel", background="#f8fafc", foreground="#334155")
        style.configure("TButton", padding=(10, 5))
        style.configure("Treeview", rowheight=28, font=("Sans", 10))
        style.configure("Title.TLabel", font=("Sans", 20, "bold"), foreground="#0f172a")
        header = ttk.Frame(self.root, padding=(18, 12, 18, 5))
        header.pack(fill="x")
        ttk.Label(header, text="扫频观察器", style="Title.TLabel").pack(side="left")
        ttk.Label(header, text="每次扫频，一张原因与结果对照图", foreground="#64748b").pack(side="left", padx=18)
        controls = ttk.Frame(self.root, padding=(18, 4))
        controls.pack(fill="x")
        ttk.Label(controls, text="串口").pack(side="left")
        self.port = tk.StringVar(value=self.args.port)
        ports = sorted({self.args.port, *(port.device for port in list_ports.comports())})
        ttk.Combobox(controls, textvariable=self.port, values=ports, width=20).pack(side="left", padx=(6, 12))
        self.baud = tk.StringVar(value=str(self.args.baud))
        ttk.Label(controls, text="波特率").pack(side="left")
        ttk.Entry(controls, textvariable=self.baud, width=8).pack(side="left", padx=(6, 12))
        self.connect_button = ttk.Button(controls, text="连接", command=self.connect)
        self.connect_button.pack(side="left", padx=3)
        self.disconnect_button = ttk.Button(controls, text="断开", command=self.disconnect, state="disabled")
        self.disconnect_button.pack(side="left", padx=3)
        self.pause_button = ttk.Button(controls, text="暂停显示", command=self.toggle_pause)
        self.pause_button.pack(side="left", padx=(16, 3))
        ttk.Button(controls, text="跟随最新", command=self.follow_latest).pack(side="left", padx=3)
        ttk.Button(controls, text="保存当前图", command=self.save_current).pack(side="left", padx=3)
        ttk.Button(controls, text="回放日志…", command=self.open_log).pack(side="left", padx=3)

        self.connection_text = tk.StringVar(value="等待连接")
        self.telemetry_text = tk.StringVar(value="母线 —    电流 —    状态 —")
        self.view_text = tk.StringVar(value="实时显示 · 串口只读")
        self.receive_text = tk.StringVar(value="尚未接收数据")
        status = ttk.Frame(self.root, padding=(18, 5))
        status.pack(fill="x")
        ttk.Label(status, textvariable=self.connection_text, foreground="#047857").pack(side="left")
        ttk.Label(status, textvariable=self.telemetry_text).pack(side="left", padx=22)
        ttk.Label(status, textvariable=self.receive_text, foreground="#64748b").pack(side="left", padx=6)
        ttk.Label(status, textvariable=self.view_text, foreground="#1d4ed8").pack(side="right")
        self.fault_text = tk.StringVar()
        ttk.Label(self.root, textvariable=self.fault_text, foreground="#b91c1c", padding=(18, 0)).pack(fill="x")

        panes = ttk.Panedwindow(self.root, orient="horizontal")
        panes.pack(fill="both", expand=True, padx=12)
        history_frame = ttk.Frame(panes, width=230)
        panes.add(history_frame, weight=0)
        ttk.Label(history_frame, text="本次连接的扫频记录", padding=(5, 8)).pack(anchor="w")
        self.history = ttk.Treeview(history_frame, columns=("time", "state"), selectmode="browse", height=16)
        self.history.heading("#0", text="序号")
        self.history.column("#0", width=50, stretch=False)
        self.history.heading("time", text="接收时间")
        self.history.column("time", width=84, stretch=False)
        self.history.heading("state", text="状态")
        self.history.column("state", width=90)
        self.history.pack(fill="both", expand=True)
        self.history.bind("<<TreeviewSelect>>", self.select_history)
        ttk.Label(history_frame, text="选择旧记录可查看当时原因\n暂停仅冻结图，仍收取并存图", padding=(5, 8),
                  foreground="#64748b").pack(anchor="w")
        plot_frame = ttk.Frame(panes)
        panes.add(plot_frame, weight=1)
        self.figure = Figure(figsize=(12, 6), dpi=100)
        self.canvas = FigureCanvasTkAgg(self.figure, master=plot_frame)
        self.canvas.get_tk_widget().pack(fill="both", expand=True)
        toolbar = NavigationToolbar2Tk(self.canvas, plot_frame, pack_toolbar=False)
        toolbar.update()
        toolbar.pack(fill="x")
        draw_scan(self.figure, None, self.config)
        self.canvas.draw_idle()

        bottom = ttk.Frame(self.root, padding=(18, 5, 18, 10))
        bottom.pack(fill="x")
        self.save_text = tk.StringVar(value=f"自动保存到：{self.args.output.resolve()}")
        ttk.Label(bottom, textvariable=self.save_text, foreground="#64748b").pack(anchor="w")
        self.log = tk.Text(bottom, height=4, wrap="none", font=("Monospace", 9), bg="#0f172a",
                           fg="#cbd5e1", relief="flat", state="disabled")
        self.log.pack(fill="x", pady=(5, 0))

    def connect(self, replay=None):
        if self.receiver is not None:
            return
        try:
            baud = int(self.baud.get())
            if baud <= 0:
                raise ValueError
            stamp = datetime.now(ZoneInfo("Asia/Shanghai")).strftime("%Y%m%d_%H%M%S_%f")
            folder = self.args.output / (("replay_" if replay else "serial_") + stamp)
            folder.mkdir(parents=True)
            self.config = FirmwareConfig.from_project(PROJECT)
            (folder / "session.json").write_text(json.dumps({"source": str(replay or self.port.get()),
                "baud": baud, "timezone": "Asia/Shanghai", "firmware_config": self.config.__dict__},
                ensure_ascii=False, indent=2), encoding="utf-8")
        except (OSError, ValueError) as error:
            self.connection_text.set(f"无法开始接收：{error or '波特率必须是正整数'}")
            return
        self.generation += 1
        self.folder = folder
        self.parser = LogParser(self.config)
        self.framer = LineFramer()
        self.received_bytes = 0
        self.last_received = None
        self.connected_at = None
        self.receive_text.set("等待串口数据")
        self.records.clear()
        self.history.delete(*self.history.get_children())
        self.selected = None
        self.following = True
        self.dirty = True
        self.receiver = Receiver(self.messages, self.generation, folder, self.port.get(), baud, replay)
        self.connection_text.set("正在打开日志…" if replay else f"正在连接 {self.port.get()}…")
        self.connect_button.configure(state="disabled")
        self.disconnect_button.configure(state="normal")
        self.receiver.start()

    def disconnect(self):
        if self.receiver is not None:
            self.receiver.stop()
            self.connection_text.set("正在停止接收…")

    def toggle_pause(self):
        self.paused = not self.paused
        self.pause_button.configure(text="继续显示" if self.paused else "暂停显示")
        self.view_text.set("显示已暂停 · 仍接收、自动存图" if self.paused else "实时显示 · 串口只读")
        if not self.paused:
            self.follow_latest()

    def follow_latest(self):
        self.paused = False
        self.following = True
        self.pause_button.configure(text="暂停显示")
        self.view_text.set("实时显示 · 串口只读")
        self.selected = next(reversed(self.records), None) if self.records else None
        self.dirty = True

    def select_history(self, _event=None):
        selected = self.history.selection()
        if selected:
            self.selected = int(selected[0])
            self.following = False
            self.view_text.set("查看历史 · 仍接收、自动存图")
            self._render()

    def _append_log(self, lines):
        if not lines:
            return
        self.log.configure(state="normal")
        self.log.insert("end", "\n".join(lines) + "\n")
        count = int(self.log.index("end-1c").split(".")[0])
        if count > 500:
            self.log.delete("1.0", f"{count - 400}.0")
        self.log.see("end")
        self.log.configure(state="disabled")

    def _events(self, events):
        for kind, scan in events:
            self.records[scan.number] = scan
            key = str(scan.number)
            values = (scan.started_at[11:19], scan.status)
            if not self.history.exists(key):
                self.history.insert("", "end", iid=key, text=f"#{scan.number}", values=values)
            else:
                self.history.item(key, values=values)
            if kind in ("started", "finished"):
                self.pending_exports[(self.generation, scan.number)] = (scan, self.config, self.folder)
            # 历史界面最多留200轮；原始日志及所有PNG/CSV/JSON持续留在磁盘。
            while len(self.records) > 200:
                removed, _ = self.records.popitem(last=False)
                self.history.delete(str(removed))
            if self.following and not self.paused:
                self.selected = scan.number
            self.dirty = True

    def _render(self):
        scan = self.records.get(self.selected)
        # 显示持有快照；暂停期间记录继续更新，手动保存仍应与冻结画面完全一致。
        self.displayed_scan = deepcopy(scan)
        self.displayed_config = self.config
        draw_scan(self.figure, self.displayed_scan, self.displayed_config)
        self.canvas.draw_idle()
        self.dirty = False
        self.last_draw = time.monotonic()

    def _save_pending(self):
        if not self.pending_exports:
            return
        _, (scan, config, folder) = self.pending_exports.popitem(last=False)
        try:
            path = export_scan(scan, config, folder / "scans")
            self.save_text.set(f"已自动保存：{path}")
        except OSError as error:
            self.save_text.set(f"图片保存失败，串口继续接收：{error}")

    def _poll(self):
        if self.closing:
            return
        started = time.monotonic()
        lines = []
        while time.monotonic() - started < 0.025:
            try:
                generation, kind, payload = self.messages.get_nowait()
            except Empty:
                break
            if generation != self.generation:
                continue
            if kind == "data":
                self.received_bytes += len(payload)
                self.last_received = time.monotonic()
                for line in self.framer.feed(payload):
                    lines.append(line)
                    self._events(self.parser.feed(line))
            elif kind == "ended":
                self._events(self.parser.close())
                self.connection_text.set(payload if "失败" not in self.connection_text.get() else self.connection_text.get())
                self.receiver = None
                self.connect_button.configure(state="normal")
                self.disconnect_button.configure(state="disabled")
            elif kind == "error":
                self.connection_text.set(f"连接失败：{payload}")
                lines.append(f"[上位机] {payload}")
            elif kind == "connected":
                self.connection_text.set(payload)
                self.connected_at = time.monotonic()
        self._append_log(lines)
        data = self.parser.telemetry
        self.telemetry_text.set(f"母线 {data['voltage']}    电流 {data['current']}    状态 {data['state']}")
        self.fault_text.set(data["fault"])
        if self.last_received is not None:
            age = time.monotonic() - self.last_received
            self.receive_text.set(f"已收 {self.received_bytes / 1024:.1f} KiB · {age:.0f}秒前更新")
        elif self.connected_at is not None and self.receiver is not None:
            self.receive_text.set(f"等待数据 · {time.monotonic() - self.connected_at:.0f}秒")
        if self.dirty and not self.paused and time.monotonic() - self.last_draw > 0.20:
            self._render()
        self._save_pending()
        self.after_id = self.root.after(75, self._poll)

    def save_current(self):
        scan = self.displayed_scan
        if scan is None:
            messagebox.showinfo("保存图片", "还没有收到扫频记录。", parent=self.root)
            return
        path = filedialog.asksaveasfilename(parent=self.root, title="保存本次原因和扫频结果",
                                          defaultextension=".png", initialfile=f"scan_{scan.number:04d}.png",
                                          filetypes=[("PNG图片", "*.png")])
        if path:
            figure = Figure(figsize=(14, 6.5), dpi=140)
            draw_scan(figure, scan, self.displayed_config)
            try:
                figure.savefig(path, dpi=140, facecolor=figure.get_facecolor())
                self.save_text.set(f"已保存：{path}")
            except OSError as error:
                messagebox.showerror("保存失败", str(error), parent=self.root)

    def open_log(self):
        if self.receiver is not None:
            messagebox.showinfo("回放日志", "请先断开当前接收，再选择日志回放。", parent=self.root)
            return
        path = filedialog.askopenfilename(parent=self.root, title="回放串口日志",
                                         filetypes=[("串口日志", "*.log *.txt"), ("全部文件", "*")])
        if path:
            self.connect(Path(path))

    def close(self):
        if self.closing:
            return
        self.closing = True
        if self.after_id:
            self.root.after_cancel(self.after_id)
        if self.receiver is not None:
            self.receiver.stop()
            self.receiver.join(timeout=0.5)
        # 将已到达队列的数据收完再保存，关闭窗口也不丢弃最后一轮。
        while True:
            try:
                generation, kind, payload = self.messages.get_nowait()
            except Empty:
                break
            if generation == self.generation and kind == "data":
                for line in self.framer.feed(payload):
                    self._events(self.parser.feed(line))
        self._events(self.parser.close("上位机关闭时本轮尚未完成"))
        while self.pending_exports:
            self._save_pending()
        self.root.destroy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/ttyACM0", help="接收串口，默认/dev/ttyACM0")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--output", type=Path, default=APP_DIR / "captures", help="自动存图及原始日志目录")
    parser.add_argument("--replay", type=Path, help="回放已有日志，代替串口")
    parser.add_argument("--no-connect", action="store_true", help="打开界面后等待手动连接")
    args = parser.parse_args()
    try:
        root = tk.Tk()
    except tk.TclError as error:
        parser.exit(1, f"无法打开Tk窗口：{error}\n请在桌面会话中运行，并安装python3-tk。\n")
    app = Monitor(root, args)
    # 从终端退出或停止进程时也归还串口，并保存尚未结束的一轮。
    for signum in (signal.SIGINT, signal.SIGTERM):
        signal.signal(signum, lambda _signum, _frame: root.after_idle(app.close))
    root.mainloop()


if __name__ == "__main__":
    main()
