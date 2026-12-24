"""
CiderBus Python ctypes binding (zero third-party dependencies).
Wraps the C11 public API exposed by idevice_driver.dll / idevice_driver.so.
"""

from __future__ import annotations

import ctypes
import os
import platform
from ctypes import (
    POINTER,
    Structure,
    byref,
    c_char,
    c_char_p,
    c_int,
    c_size_t,
    c_uint8,
    c_uint16,
    c_uint32,
    c_uint64,
    c_void_p,
)
from typing import List


class SerialMeta(Structure):
    _fields_ = [
        ("cpid", c_uint16),
        ("cprv", c_uint8),
        ("cpfm", c_uint8),
        ("scep", c_uint8),
        ("bdid", c_uint8),
        ("ecid", c_uint64),
        ("ibfl", c_uint8),
        ("has_cpid", c_int),
        ("has_ecid", c_int),
        ("srtg", c_char * 64),
        ("srnm", c_char * 64),
        ("nonc", c_char * 128),
        ("udid", c_char * 64),
    ]


class DeviceInfo(Structure):
    _fields_ = [
        ("device_id", c_uint32),
        ("vendor_id", c_uint16),
        ("product_id", c_uint16),
        ("bcd_device", c_uint16),
        ("bus_number", c_uint8),
        ("device_address", c_uint8),
        ("mode", c_int),
        ("serial", c_char * 256),
        ("meta", SerialMeta),
    ]


class DfuStatus(Structure):
    _fields_ = [
        ("status", c_uint8),
        ("poll_timeout_ms", c_uint32),
        ("state", c_uint8),
        ("string_index", c_uint8),
    ]


def _load_library(path: str | None = None) -> ctypes.CDLL:
    if path is None:
        path = os.environ.get("CIDERBUS_LIB")
    if path is None:
        default_name = "idevice_driver.dll" if platform.system() == "Windows" else "idevice_driver.so"
        path = default_name
    lib = ctypes.CDLL(path)

    lib.idevice_status_str.argtypes = [c_int]
    lib.idevice_status_str.restype = c_char_p
    lib.idevice_mode_str.argtypes = [c_int]
    lib.idevice_mode_str.restype = c_char_p
    lib.idevice_parse_serial_string.argtypes = [c_char_p, POINTER(SerialMeta)]
    lib.idevice_parse_serial_string.restype = c_int

    lib.idevice_context_create.argtypes = [POINTER(c_void_p)]
    lib.idevice_context_create.restype = c_int
    lib.idevice_context_destroy.argtypes = [c_void_p]
    lib.idevice_enumerate.argtypes = [c_void_p, POINTER(POINTER(DeviceInfo)), POINTER(c_size_t)]
    lib.idevice_enumerate.restype = c_int
    lib.idevice_free_list.argtypes = [POINTER(DeviceInfo)]
    return lib


class CiderBusError(RuntimeError):
    pass


class CiderBus:
    """High-level Python context manager for CiderBus."""

    def __init__(self, lib_path: str | None = None) -> None:
        self._lib = _load_library(lib_path)
        self._ctx = c_void_p()
        rc = self._lib.idevice_context_create(byref(self._ctx))
        if rc != 0:
            raise CiderBusError(self.status_str(rc))

    def close(self) -> None:
        if getattr(self, "_ctx", None) and self._ctx.value:
            self._lib.idevice_context_destroy(self._ctx)
            self._ctx = c_void_p()

    def __enter__(self) -> "CiderBus":
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def __del__(self) -> None:
        self.close()

    def status_str(self, code: int) -> str:
        return self._lib.idevice_status_str(code).decode("utf-8", errors="replace")

    def mode_str(self, mode: int) -> str:
        return self._lib.idevice_mode_str(mode).decode("utf-8", errors="replace")

    def parse_serial(self, serial: str) -> SerialMeta:
        meta = SerialMeta()
        rc = self._lib.idevice_parse_serial_string(serial.encode("utf-8"), byref(meta))
        if rc != 0:
            raise CiderBusError(self.status_str(rc))
        return meta

    def enumerate(self) -> List[dict]:
        arr = POINTER(DeviceInfo)()
        count = c_size_t(0)
        rc = self._lib.idevice_enumerate(self._ctx, byref(arr), byref(count))
        if rc != 0:
            raise CiderBusError(self.status_str(rc))
        try:
            devices = []
            for i in range(count.value):
                d = arr[i]
                devices.append({
                    "device_id": d.device_id,
                    "vendor_id": d.vendor_id,
                    "product_id": d.product_id,
                    "mode": self.mode_str(d.mode),
                    "serial": d.serial.decode("utf-8", errors="replace"),
                    "udid": d.meta.udid.decode("utf-8", errors="replace"),
                    "ecid": d.meta.ecid if d.meta.has_ecid else None,
                })
            return devices
        finally:
            if arr:
                self._lib.idevice_free_list(arr)


if __name__ == "__main__":
    with CiderBus() as cb:
        m = cb.parse_serial("CPID:8110 ECID:001A2B3C4D5E6F7A SRTG:[iBoot-6338]")
        assert m.has_cpid == 1 and m.cpid == 0x8110
        assert m.has_ecid == 1 and m.ecid == 0x001A2B3C4D5E6F7A
        assert m.srtg == b"iBoot-6338"
        devs = cb.enumerate()
        print(f"Python CiderBus binding OK ({len(devs)} physical USB device(s) found)")
