"""Per-installation Windows lock and atomic file replacement."""
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import hashlib
import os
from pathlib import Path
import shutil
import tempfile


@contextmanager
def game_lock(game):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    key = hashlib.sha256(str(game).casefold().encode("utf-8")).hexdigest()
    kernel.CreateMutexW.argtypes = (wintypes.LPVOID,wintypes.BOOL,wintypes.LPCWSTR)
    kernel.CreateMutexW.restype = wintypes.HANDLE
    kernel.WaitForSingleObject.argtypes = (wintypes.HANDLE,wintypes.DWORD)
    kernel.ReleaseMutex.argtypes = (wintypes.HANDLE,)
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    handle = kernel.CreateMutexW(None,False,"Local\\EverMaidenNativePatch-" + key)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        if kernel.WaitForSingleObject(handle,0) not in (0,0x80):
            raise ValueError("같은 게임 폴더에서 패치 작업이 진행 중입니다.")
        try:
            yield
        finally:
            kernel.ReleaseMutex(handle)
    finally:
        kernel.CloseHandle(handle)


def replace(source,dest,expected=None):
    dest.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.NamedTemporaryFile(prefix=".ever-pc-",dir=dest.parent,delete=False) as fp:
        temp = Path(fp.name)
    try:
        shutil.copyfile(source,temp)
        if expected is not None:
            with temp.open("rb") as check:
                if hashlib.file_digest(check, "sha256").hexdigest() != expected:
                    raise ValueError(f"복사한 파일의 해시가 다릅니다. {dest.name}")
        os.replace(temp,dest)
    finally:
        temp.unlink(missing_ok=True)
