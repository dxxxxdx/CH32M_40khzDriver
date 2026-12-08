"""上位机测试：日志关联、分包、故障中止、真实POSIX串口接口和图片导出。"""

import json
import os
from pathlib import Path
from queue import Empty, SimpleQueue
import select
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from plotting import configure_fonts, export_scan
from protocol import FirmwareConfig, LineFramer, LogParser
from transport import Receiver


CONFIG = FirmwareConfig()


def analysis(values="110;120;90;95", result="rescan", tick=1000):
    return f"[POWER] analyze t={tick} base_step=-15 base=100mA probes=[{values}] result={result}"


def scan_lines(count=64):
    return (["[SCAN] Hz,mA"] +
            [f"{CONFIG.frequency(-32 + i)},{500 if i == 17 else -150}" for i in range(count)] +
            ["[SCAN] end"])


class ParserTests(unittest.TestCase):
    def setUp(self):
        self.parser = LogParser(CONFIG)

    def feed(self, lines):
        return [event for line in lines for event in self.parser.feed(line)]

    def test_cause_paired_with_curve_and_threshold_from_firmware(self):
        self.feed([analysis(), "[POWER] rescan: all probe gaps <= 70mA", "[POWER] scan start"])
        result = self.feed(scan_lines())[-1][1]
        self.assertEqual(result.status, "完成")
        self.assertEqual(result.analysis.groups, [[110], [120], [90], [95]])
        self.assertEqual(result.threshold_ma, 70)
        self.assertEqual(result.peak, (39344, 500))

    def test_missing_analysis_does_not_reuse_previous_scan(self):
        self.feed([analysis(), "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"] + scan_lines())
        self.feed(["[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"])
        self.assertIsNone(self.parser.active.analysis)
        self.assertIn("缺少本轮", self.parser.active.notes[0])

    def test_new_analysis_invalidates_unconsumed_old_rescan(self):
        self.feed([analysis(), "[POWER] rescan: all probe gaps <= 60mA", analysis(result="keep"), "[POWER] scan start"])
        self.assertIsNone(self.parser.active.analysis)
        self.assertEqual(self.parser.active.reason, "触发信息缺失")

    def test_boot_scan_has_no_fabricated_cause(self):
        self.feed(["[BOOT] CH32M", "[POWER] mode=debug-tracking", "[POWER] scan start"])
        self.assertEqual(self.parser.active.reason, "上电初扫")
        self.assertIsNone(self.parser.active.analysis)

    def test_first_retry_is_not_a_scan_and_second_rescan_keeps_both_rounds(self):
        events = self.feed([analysis(result="retry") + " step=-15 no_improve=1/2"])
        self.assertEqual(events, [])
        self.assertIsNone(self.parser.active)
        self.feed([analysis(tick=2560) + " no_improve=2/2",
                   "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"])
        current = self.parser.active.analysis
        self.assertEqual(current.no_improve_count, 2)
        self.assertEqual(len(current.previous_rounds), 1)
        self.assertEqual(current.previous_rounds[0].tick_ms, 1000)
        self.assertEqual(current.previous_rounds[0].result, "retry")

    def test_significant_keep_breaks_confirmation_streak(self):
        self.feed([analysis(result="retry") + " step=-15 no_improve=1/2",
                   analysis(result="keep", tick=2560) + " step=-15 no_improve=0/2",
                   analysis(result="retry", tick=4120) + " step=-15 no_improve=1/2",
                   analysis(tick=5680) + " no_improve=2/2",
                   "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"])
        previous = self.parser.active.analysis.previous_rounds
        self.assertEqual([a.tick_ms for a in previous], [4120])

    def test_missing_first_confirmation_is_reported_not_invented(self):
        self.feed([analysis(tick=2560) + " no_improve=2/2",
                   "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"])
        self.assertEqual(self.parser.active.analysis.previous_rounds, [])
        self.assertTrue(any("前一轮" in note for note in self.parser.active.notes))

    def test_stale_retry_cannot_be_paired_after_a_long_gap(self):
        self.feed([analysis(result="retry") + " step=-15 no_improve=1/2",
                   analysis(tick=10000) + " no_improve=2/2",
                   "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"])
        self.assertEqual(self.parser.active.analysis.previous_rounds, [])

    def test_confirmation_count_can_be_configured_above_two(self):
        self.feed([analysis(result="retry") + " step=-15 no_improve=1/3",
                   analysis(result="retry", tick=2560) + " step=-15 no_improve=2/3",
                   analysis(tick=4120) + " no_improve=3/3",
                   "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"])
        self.assertEqual(len(self.parser.active.analysis.previous_rounds), 2)

    def test_csv_without_scan_start_keeps_the_trigger(self):
        self.feed([analysis(), "[POWER] rescan: all probe gaps <= 60mA"])
        result = self.feed(scan_lines())[-1][1]
        self.assertIsNotNone(result.analysis)
        self.assertEqual(result.status, "完成")

    def test_legacy_three_frame_groups_preserved(self):
        self.feed([analysis("110,111,112;120,121,122;90,91,92;95,96,97"),
                   "[POWER] rescan: absolute gap <= 60mA", "[POWER] scan start"])
        self.assertEqual(self.parser.active.analysis.groups[1], [120, 121, 122])

    def test_short_and_out_of_order_curves_not_marked_complete(self):
        result = self.feed(["[POWER] scan start"] + scan_lines(63))[-1][1]
        self.assertEqual(result.status, "数据不完整")
        lines = scan_lines()
        lines[3] = lines[2]
        result = self.feed(["[POWER] scan start"] + lines)[-1][1]
        self.assertEqual(result.status, "数据不完整")

    def test_fault_and_reboot_abort_an_active_scan(self):
        self.feed(["[POWER] scan start", "[SCAN] Hz,mA", "38627,-150"])
        result = self.feed(["[FAULT] current average=3000 mA, PWM stopped"])[-1][1]
        self.assertEqual(result.status, "中止")
        self.feed([analysis(), "[POWER] rescan: all probe gaps <= 60mA", "[BOOT] CH32M", "[POWER] scan start"])
        self.assertIsNone(self.parser.active.analysis)
        self.assertEqual(self.parser.active.reason, "上电初扫")

    def test_framing_handles_noise_fragmentation_and_oversized_line(self):
        framer = LineFramer(limit=120)
        chunks = [b"\xe4[POWER] scan st", b"art\r\n[SCAN] Hz,mA\r", b"\n38627,-150\r\n"]
        for chunk in chunks:
            self.feed(framer.feed(chunk))
        self.assertEqual(self.parser.active.points, [(38627, -150)])
        self.assertEqual(framer.feed(b"x" * 121), [])
        self.assertEqual(framer.feed(b"bad\n[VBUS] 19900 mV\n"), ["[VBUS] 19900 mV"])

    def test_bad_analysis_and_very_large_numeric_rows_do_not_crash(self):
        self.feed([analysis("1;bad;3;4"), "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start",
                   "[SCAN] Hz,mA", "9" * 5000 + ",1", "38627,-150"])
        self.assertIsNone(self.parser.active.analysis)
        self.assertEqual(self.parser.active.points, [(38627, -150)])

    def test_export_contains_same_trigger_and_raw_signed_curve(self):
        self.feed([analysis(), "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"] + scan_lines())
        # 完成事件归还active，因此从第二次回放的返回值取本轮记录。
        record = self.feed([analysis(), "[POWER] rescan: all probe gaps <= 60mA", "[POWER] scan start"] + scan_lines())[-1][1]
        configure_fonts()
        with tempfile.TemporaryDirectory() as folder:
            png = export_scan(record, CONFIG, folder)
            self.assertGreater(png.stat().st_size, 10000)
            data = json.loads(png.with_suffix(".json").read_text())
            self.assertEqual(data["analysis"]["base_ma"], 100)
            self.assertEqual(data["points"][0][1], -150)
            self.assertEqual(len(png.with_suffix(".csv").read_text().splitlines()), 65)


@unittest.skipUnless(os.name == "posix", "POSIX伪终端验证")
class ReceiverTests(unittest.TestCase):
    def test_serial_read_is_lossless_and_does_not_transmit(self):
        master, slave = os.openpty()
        queue = SimpleQueue()
        with tempfile.TemporaryDirectory() as folder:
            receiver = Receiver(queue, 1, folder, port=os.ttyname(slave))
            try:
                receiver.start()
                _, kind, payload = queue.get(timeout=2)
                self.assertEqual(kind, "connected", payload)
                message = (analysis() + "\r\n[POWER] rescan: all probe gaps <= 60mA\r\n").encode()
                for offset in range(0, len(message), 13):
                    os.write(master, message[offset:offset + 13])
                received = bytearray()
                deadline = time.monotonic() + 2
                while len(received) < len(message) and time.monotonic() < deadline:
                    try:
                        _, kind, payload = queue.get(timeout=0.1)
                        if kind == "data":
                            received.extend(payload)
                    except Empty:
                        pass
                self.assertEqual(bytes(received), message)
                self.assertFalse(select.select([master], [], [], 0.03)[0], "只读上位机不应向设备发送数据")
                receiver.stop()
                receiver.join(timeout=2)
                self.assertFalse(receiver.is_alive())
                self.assertEqual(Path(folder, "serial.log").read_bytes(), message)
            finally:
                receiver.stop()
                receiver.join(timeout=2)
                os.close(master)
                os.close(slave)


if __name__ == "__main__":
    unittest.main()
