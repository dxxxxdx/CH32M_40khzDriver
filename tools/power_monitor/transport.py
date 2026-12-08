"""只接收串口或回放日志；工作线程不调用Tk，也不向设备发送数据。"""

from pathlib import Path
from threading import Event, Thread

import serial


class Receiver(Thread):
    def __init__(self, queue, generation, folder, port="/dev/ttyACM0", baud=115200, replay=None):
        super().__init__(daemon=True, name="serial-log-reader")
        self.queue = queue
        self.generation = generation
        self.folder = Path(folder)
        self.port = port
        self.baud = baud
        self.replay = Path(replay) if replay else None
        self.stopping = Event()

    def post(self, kind, value):
        self.queue.put((self.generation, kind, value))

    def stop(self):
        self.stopping.set()

    def run(self):
        connection = None
        try:
            if self.replay:
                connection = self.replay.open("rb")
            else:
                connection = serial.Serial(port=None, baudrate=self.baud, timeout=0.1,
                                           xonxoff=False, rtscts=False, dsrdtr=False, exclusive=True)
                connection.dtr = False
                connection.rts = False
                connection.port = self.port
                connection.open()
            self.folder.mkdir(parents=True, exist_ok=True)
            self.post("connected", f"回放：{self.replay}" if self.replay else f"已连接 {self.port} · {self.baud} baud")
            with (self.folder / "serial.log").open("ab") as log:
                while not self.stopping.is_set():
                    size = 1024 if self.replay else min(max(connection.in_waiting, 1), 4096)
                    chunk = connection.read(size)
                    if not chunk:
                        if self.replay:
                            break
                        continue
                    log.write(chunk)
                    log.flush()
                    self.post("data", chunk)
                    if self.replay:
                        self.stopping.wait(0.025)
        except (OSError, serial.SerialException, ValueError) as error:
            self.post("error", str(error))
        finally:
            if connection is not None:
                try:
                    connection.close()
                except OSError as error:
                    self.post("error", str(error))
            self.post("ended", "回放结束" if self.replay else "串口已断开")
