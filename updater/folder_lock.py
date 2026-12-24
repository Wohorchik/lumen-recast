"""One change of an install at a time: the updater (lumen_updater.py) and the setup (installer/prepare_za.py) hold this
lock on the release folder while they replace files in it.

The lock is a byte range of updates/install.lock held by the system, so it goes away with the process that holds it,
also after a crash or a cancelled setup; the file itself stays and means nothing.
"""
import os
from pathlib import Path

LOCK_FILE = Path('updates') / 'install.lock'


class FolderBusy(Exception):
    """Another updater or setup is working in the same release folder."""


class FolderLock:
    """with FolderLock(root): ...   Raises FolderBusy at once when the lock is taken, OSError when root is not writable."""

    def __init__(self, root):
        self.path = Path(root).resolve() / LOCK_FILE
        self.fd = None

    def __enter__(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd = os.open(self.path, os.O_RDWR | os.O_CREAT, 0o666)
        try:
            if os.name == 'nt':
                import msvcrt
                msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            os.close(fd)
            raise FolderBusy(str(self.path)) from None
        self.fd = fd
        return self

    def __exit__(self, *exc):
        if os.name == 'nt':
            import msvcrt
            os.lseek(self.fd, 0, os.SEEK_SET)
            msvcrt.locking(self.fd, msvcrt.LK_UNLCK, 1)
        os.close(self.fd)
        self.fd = None
        return False
