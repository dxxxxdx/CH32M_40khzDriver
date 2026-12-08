"""同一份绘图逻辑用于Tk实时显示和每轮自动保存的PNG。"""

import csv
import json
from pathlib import Path

from matplotlib import font_manager, rcParams
from matplotlib.backends.backend_agg import FigureCanvasAgg
from matplotlib.figure import Figure


def configure_fonts():
    available = {entry.name for entry in font_manager.fontManager.ttflist}
    preferred = ["Noto Sans CJK SC", "Microsoft YaHei", "SimHei", "WenQuanYi Zen Hei", "PingFang SC", "Noto Sans CJK JP"]
    rcParams["font.family"] = [name for name in preferred if name in available] + ["DejaVu Sans"]
    rcParams["axes.unicode_minus"] = False


def draw_analysis(ax, analysis, config, threshold, title, compact=False, show_hz=True):
    base = analysis.base_ma
    ax.set_title(title, loc="left", pad=10, fontsize=10 if compact else 12)
    ax.axhspan(base - threshold, base + threshold, color="#dbeafe", alpha=0.8,
               label=f"基准 ±{threshold} mA")
    ax.axhline(base, color="#334155", lw=1.2, ls="--")
    all_values = [base]
    for offset, values in zip(config.offsets, analysis.groups):
        all_values.extend(values)
        xs = [offset + (i - (len(values) - 1) / 2) * 0.10 for i in range(len(values))]
        outside = any(abs(value - base) > threshold for value in values)
        color = "#ea580c" if outside else "#2563eb"
        ax.scatter(xs, values, s=40 if compact else 60, color=color, edgecolors="white", zorder=4)
        annotation = "/".join(str(value) for value in values)
        delta = "/".join(f"{value - base:+d}" for value in values)
        ax.annotate(f"{annotation}\nΔ {delta}", (offset, max(values)),
                    xytext=(0, 8 if compact else 12), textcoords="offset points", ha="center",
                    fontsize=8 if compact else 9, color=color)
    ax.scatter([0], [base], marker="D", s=50 if compact else 75, color="#0f172a", zorder=5)
    ax.annotate(f"基准 {base}", (0, base), xytext=(0, -18 if compact else -25), textcoords="offset points",
                ha="center", fontsize=9 if compact else 10, weight="bold")
    offsets = sorted(set(config.offsets) | {0})
    labels = []
    for offset in offsets:
        label = "基准" if offset == 0 else f"{offset:+d}步"
        if show_hz:
            step = analysis.base_step + offset
            label += f"\n{analysis.frequencies.get(step, config.frequency(step))} Hz"
        labels.append(label)
    ax.set_xticks(offsets, labels, fontsize=8 if compact else 9)
    ax.set_xlim(min(offsets) - 0.5, max(offsets) + 0.5)
    low, high = min(all_values + [base - threshold]), max(all_values + [base + threshold])
    span = max(high - low, 80)
    ax.set_ylim(low - span * 0.35, high + span * (0.75 if compact else 0.45))
    ax.legend(loc="upper left", fontsize=8 if compact else 9, frameon=False)


def draw_scan(figure, scan, config):
    figure.clear()
    figure.set_facecolor("#f8fafc")
    analysis = scan.analysis if scan else None
    previous = analysis.previous_rounds[-1] if analysis and analysis.previous_rounds else None
    earlier = None
    if previous is not None:
        grid = figure.add_gridspec(2, 2, width_ratios=[1, 1.3], hspace=0.65)
        earlier = figure.add_subplot(grid[0, 0])
        left = figure.add_subplot(grid[1, 0])
        right = figure.add_subplot(grid[:, 1])
    else:
        left, right = figure.subplots(1, 2, gridspec_kw={"width_ratios": [1, 1.3]})
    figure.subplots_adjust(left=0.075, right=0.975, bottom=0.20, top=0.77, wspace=0.26)
    for ax in ([left, right, earlier] if earlier is not None else [left, right]):
        ax.set_facecolor("white")
        ax.spines[["top", "right"]].set_visible(False)
        ax.grid(axis="y", color="#e2e8f0")
        ax.set_axisbelow(True)
        ax.set_ylabel("电流 / mA")
    if scan is None:
        figure.suptitle("扫频观察器", x=0.075, ha="left", fontsize=19, weight="bold")
        left.text(0.5, 0.5, "等待重扫前的扰动分析", ha="center", transform=left.transAxes)
        right.text(0.5, 0.5, "等待 [SCAN] Hz,mA 数据", ha="center", transform=right.transAxes)
        return
    figure.suptitle(f"第 {scan.number} 次扫频 · {scan.reason}", x=0.075, y=0.96,
                   ha="left", fontsize=18, weight="bold", color="#0f172a")
    figure.text(0.075, 0.875, f"{scan.started_at.replace('T', ' ')}    状态：{scan.status}"
                f"    已收 {len(scan.points)}/{scan.expected_count} 点", color="#475569", fontsize=10)
    left.set_title("触发原因：基准与周围四点", loc="left", pad=12, fontsize=12)
    if analysis is None:
        explanation = "上电首次扫频\n没有扰动触发值" if scan.reason == "上电初扫" else "未收到本轮扰动分析\n原因未知，不借用上轮数据"
        left.text(0.5, 0.5, explanation, ha="center", va="center", transform=left.transAxes,
                  color="#64748b", linespacing=1.8)
        left.set_xticks([])
    else:
        base = analysis.base_ma
        threshold = scan.threshold_ma
        if earlier is not None:
            draw_analysis(earlier, previous, config, threshold,
                          f"待确认 {previous.no_improve_count}/{previous.confirm_count} · 继续运行{config.run_ms} ms",
                          compact=True, show_hz=False)
        title = (f"无改善确认 {analysis.no_improve_count}/{analysis.confirm_count} · 触发全扫"
                 if analysis.no_improve_count else "触发原因：基准与周围四点")
        draw_analysis(left, analysis, config, threshold, title, compact=earlier is not None)
        observed = max(abs(value - base) for group in analysis.groups for value in group)
        conclusion = (f"固件判定重扫：全部扰动差值 ≤ {threshold} mA" if observed <= threshold else
                      f"固件判定重扫，但记录差值最大为 {observed} mA；核对固件版本/门槛")
        if analysis.no_improve_count:
            conclusion += f" · 连续确认 {analysis.no_improve_count}/{analysis.confirm_count}"
        figure.text(0.075, 0.085, f"t={analysis.tick_ms} ms · {conclusion}", fontsize=10,
                    color="#475569" if observed <= threshold else "#c2410c")
    right.set_title("本次全扫结果", loc="left", pad=12, fontsize=12)
    right.set_xlabel("频率 / kHz")
    right.axhline(0, color="#94a3b8", ls=":", lw=0.8)
    if scan.points:
        frequency = [point[0] / 1000 for point in scan.points]
        current = [point[1] for point in scan.points]
        right.plot(frequency, current, "o-", color="#059669", ms=3.3, lw=1.6)
        peak_hz, peak_ma = scan.peak
        right.scatter([peak_hz / 1000], [peak_ma], color="#dc2626", s=65, zorder=5)
        prefix = "最大采样点" if scan.status == "完成" else "当前最大点（结果未完整）"
        right.text(0.98, 0.96, f"{prefix}\n{peak_hz} Hz · {peak_ma} mA", ha="right", va="top",
                   transform=right.transAxes, color="#b91c1c", fontsize=11,
                   bbox={"fc": "white", "ec": "#e2e8f0", "boxstyle": "round,pad=0.4"})
        right.margins(y=0.20)
        if analysis is not None:
            base_hz = analysis.frequencies.get(analysis.base_step, config.frequency(analysis.base_step))
            right.axvline(base_hz / 1000, color="#64748b", ls="--", lw=1, label="重扫前运行频率")
            right.legend(loc="lower right", fontsize=9, frameon=False)
        if scan.selected_hz is not None:
            figure.text(0.56, 0.085, f"固件选定：{scan.selected_hz} Hz", color="#047857", fontsize=10)
    else:
        right.text(0.5, 0.5, "正在等待固件完成扫描并输出CSV…", ha="center", va="center",
                   transform=right.transAxes, color="#64748b")
    if scan.notes:
        figure.text(0.075, 0.025, "；".join(scan.notes)[:140], fontsize=9, color="#b45309")


def export_scan(scan, config, folder):
    """开始和结束更新同一组文件；每次扫频最终只有一张图，旁边保留原始数据。"""
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    base = folder / f"scan_{scan.number:04d}"
    figure = Figure(figsize=(14, 6.5), dpi=140)
    FigureCanvasAgg(figure)
    draw_scan(figure, scan, config)
    png = base.with_suffix(".png")
    temp = base.with_suffix(".tmp.png")
    figure.savefig(temp, dpi=140, facecolor=figure.get_facecolor())
    temp.replace(png)
    base.with_suffix(".json").write_text(
        json.dumps({"firmware_config": config.__dict__, **scan.to_dict()}, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8")
    with base.with_suffix(".csv").open("w", newline="", encoding="utf-8") as output:
        writer = csv.writer(output)
        writer.writerow(["frequency_Hz", "current_mA"])
        writer.writerows(scan.points)
    return png
