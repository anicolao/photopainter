"""Waveshare 5.65" e-Paper (F), 600x448 7-colour ACeP, on a Raspberry Pi.

Command sequence from Waveshare's epd5in65f.py (MIT licence, Copyright (c)
Waveshare team), with bounded waits: a panel that never signals ready raises
instead of hanging the frame.

Pins (BCM): RST 17, DC 25, CS 8, BUSY 24, SPI0 MOSI/SCLK. BUSY is high when
the panel is idle.

Frame buffer: one native colour code per pixel (0 black, 1 white, 2 green,
3 blue, 4 red, 5 yellow, 6 orange), packed two per byte, left pixel in the
high nibble, rows top to bottom: 134,400 bytes.
"""
import time

import RPi.GPIO as GPIO
import spidev

WIDTH, HEIGHT = 600, 448
RST, DC, CS, BUSY = 17, 25, 8, 24
CODES = {'black': 0, 'white': 1, 'green': 2, 'blue': 3, 'red': 4, 'yellow': 5, 'orange': 6}


class PanelError(Exception):
    pass


class EPD(object):
    def __init__(self):
        self.spi = None

    # ---- low level
    def _open(self):
        GPIO.setmode(GPIO.BCM)
        GPIO.setwarnings(False)
        GPIO.setup([RST, DC, CS], GPIO.OUT)
        GPIO.setup(BUSY, GPIO.IN)
        self.spi = spidev.SpiDev()
        self.spi.open(0, 0)
        self.spi.max_speed_hz = 4000000
        self.spi.mode = 0

    def close(self):
        if self.spi is not None:
            self.spi.close()
            self.spi = None
        GPIO.output(RST, 0)
        GPIO.output(DC, 0)
        GPIO.cleanup([DC, CS, BUSY])  # RST stays driven low: panel held off

    def _cmd(self, c, *data):
        GPIO.output(DC, 0)
        GPIO.output(CS, 0)
        self.spi.writebytes([c])
        GPIO.output(CS, 1)
        for d in data:
            GPIO.output(DC, 1)
            GPIO.output(CS, 0)
            self.spi.writebytes([d])
            GPIO.output(CS, 1)

    def _bulk(self, buf):
        GPIO.output(DC, 1)
        GPIO.output(CS, 0)
        for i in range(0, len(buf), 4096):
            self.spi.writebytes(list(buf[i:i + 4096]))
        GPIO.output(CS, 1)

    def _wait(self, level, what, limit):
        t = time.time()
        while GPIO.input(BUSY) != level:
            if time.time() - t > limit:
                raise PanelError('panel busy for %ds (%s)' % (limit, what))
            time.sleep(0.05)
        return time.time() - t

    def _reset(self):
        GPIO.output(RST, 1)
        time.sleep(0.6)
        GPIO.output(RST, 0)
        time.sleep(0.002)
        GPIO.output(RST, 1)
        time.sleep(0.2)

    # ---- panel operations
    def init(self):
        self._open()
        self._reset()
        self._wait(1, 'reset', 10)
        self._cmd(0x00, 0xEF, 0x08)
        self._cmd(0x01, 0x37, 0x00, 0x23, 0x23)
        self._cmd(0x03, 0x00)
        self._cmd(0x06, 0xC7, 0xC7, 0x1D)
        self._cmd(0x30, 0x3C)
        self._cmd(0x41, 0x00)
        self._cmd(0x50, 0x37)
        self._cmd(0x60, 0x22)
        self._cmd(0x61, 0x02, 0x58, 0x01, 0xC0)
        self._cmd(0xE3, 0xAA)
        time.sleep(0.1)
        self._cmd(0x50, 0x37)

    def display(self, packed):
        """Show a packed frame buffer; returns seconds spent refreshing."""
        if len(packed) != WIDTH * HEIGHT // 2:
            raise ValueError('frame buffer must be %d bytes' % (WIDTH * HEIGHT // 2))
        self._cmd(0x61, 0x02, 0x58, 0x01, 0xC0)
        self._cmd(0x10)
        self._bulk(packed)
        self._cmd(0x04)  # power on
        self._wait(1, 'power on', 30)
        self._cmd(0x12)  # refresh
        time.sleep(0.1)
        busy = self._wait(1, 'refresh', 120)
        self._cmd(0x02)  # power off
        self._wait(0, 'power off', 30)
        time.sleep(0.5)
        return busy

    def sleep(self):
        time.sleep(0.5)
        self._cmd(0x07, 0xA5)  # deep sleep; a reset wakes it


def show(packed):
    """Init, draw and put the panel back to deep sleep, whatever happens."""
    epd = EPD()
    try:
        epd.init()
        epd.display(packed)
    finally:
        try:
            if epd.spi is not None:
                epd.sleep()
        finally:
            if epd.spi is not None:
                epd.close()
