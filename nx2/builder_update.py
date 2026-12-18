"""Finish a verified Builder update after its running process exits."""
import argparse
import ctypes
import filecmp
import os
import re
import stat
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import traceback

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_wonder as wonder


def wait_for_exit(pid):
    if pid <= 0 or pid == os.getpid():
        raise ValueError('Invalid Builder process id.')
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.restype = ctypes.c_void_p
    kernel.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_bool, ctypes.c_uint32]
    kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel.OpenProcess(0x00100000, False, pid)  # SYNCHRONIZE, no termination rights
    if not handle:
        if ctypes.get_last_error() == 87:  # The process has already exited.
            return
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        if kernel.WaitForSingleObject(handle, 120_000) != 0:
            raise TimeoutError('The Builder has not closed. Close it and retry the update.')
    finally:
        kernel.CloseHandle(handle)


def replace_files(source, target, progress=lambda percent: None):
    source, target = Path(source).resolve(), Path(target).resolve()
    if source == target or source in target.parents or target in source.parents:
        raise ValueError('The update and installed Builder folders must be separate.')
    tag, old = wonder.builder_release(str(source)), wonder.builder_release(str(target))
    needed = ('WondershotBuilder.dll', 'WondershotBuilder.runtimeconfig.json',
              'tools/python/python.exe', 'tools/nx2/make_wonder.py', 'tools/nx2/builder_update.py')
    if (not wonder.BUILDER_TAG.fullmatch(tag) or
            wonder.installed_version(str(source / 'tools')) != tag or
            not all((source / name).is_file() for name in needed)):
        raise ValueError('The downloaded Builder is incomplete.')
    if not (target / 'WondershotBuilder.exe').is_file() or wonder.newer(old, tag):
        raise ValueError('The installed Builder is missing or newer than this update.')
    files = []
    for item in source.rglob('*'):
        if item.is_symlink():
            raise ValueError('The update contains a symbolic link.')
        if item.is_file() and item.name not in ('builder-update.log', 'builder_update_target.txt'):
            rel = item.relative_to(source)
            dest = (target / rel).resolve()
            if target not in dest.parents or dest.is_dir():
                raise ValueError('An installed Builder file has an invalid destination.')
            files.append(rel)
    # Write the version stamps last. A partially installed update is never current.
    files.sort(key=lambda p: (p.as_posix() in ('builder_version.txt', 'tools/version.txt'), p.as_posix()))
    transaction = Path(tempfile.mkdtemp(prefix='.builder-update-', dir=target))
    changed = []
    try:
        last = -1
        for index, rel in enumerate(files):
            percent = 100 * index // len(files)
            if percent != last:
                progress(percent)
                last = percent
            dest, backup = target / rel, transaction / 'old' / rel
            if dest.is_file() and filecmp.cmp(source / rel, dest, shallow=False):
                continue
            fresh = transaction / 'new' / rel
            fresh.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source / rel, fresh)
            existed = dest.exists()
            if existed:
                backup.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(dest, backup)
            dest.parent.mkdir(parents=True, exist_ok=True)
            replace_with_retry(fresh, dest)
            changed.append((rel, existed))
    except BaseException as original:
        failures = []
        for rel, existed in reversed(changed):
            try:
                if existed:
                    replace_with_retry(transaction / 'old' / rel, target / rel)
                else:
                    (target / rel).unlink()
            except OSError as error:
                failures.append(str(error))
        if failures:
            raise OSError(f'{original}\nRestore failed: {failures[0]}\nBackup: {transaction}') from original
        shutil.rmtree(transaction)
        raise
    shutil.rmtree(transaction)
    progress(100)
    return target / 'WondershotBuilder.exe'


def replace_with_retry(source, target):
    for attempt in range(6):
        try:
            os.replace(source, target)
            return
        except PermissionError as error:
            if getattr(error, 'winerror', None) not in (5, 32, 33) or attempt == 5:
                raise
            time.sleep(0.2 * (attempt + 1))


def _plain(path, directory=False):
    info = path.lstat()
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    return kind(info.st_mode) and not (getattr(info, "st_file_attributes", 0)
                                      & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def _staged_files(folder):
    """List only ordinary package entries; do not walk junctions or symbolic links."""
    files, dirs = set(), set()
    stack = [folder]
    while stack:
        parent = stack.pop()
        for item in parent.iterdir():
            rel = item.relative_to(folder).as_posix()
            if _plain(item):
                files.add(rel)
            elif _plain(item, directory=True):
                dirs.add(rel)
                stack.append(item)
            else:
                raise ValueError('Unexpected entry in update download.')
    return files, dirs


def prune_old_downloads(source, target, in_use=lambda folder: False, now=None):
    """Discard only older, idle stock packages in this Builder's staging directory."""
    root = source.parent
    expected_root = target.parent
    if expected_root.name.casefold() != 'wondershotbuilder-updates':
        expected_root /= 'WondershotBuilder-updates'
    if root != expected_root or not _plain(root, directory=True):
        return
    current = wonder.builder_release(str(source))
    if not wonder.BUILDER_TAG.fullmatch(current):
        return
    files, dirs = _staged_files(source)
    extras = {'builder_update_target.txt', 'builder-update.log'}
    now = time.time() if now is None else now
    for folder in root.iterdir():
        match = re.fullmatch(r'(.+)-[a-z0-9_]{8}', folder.name)
        if folder in (source, target) or not match:
            continue
        version = match[1]
        if not wonder.BUILDER_TAG.fullmatch(version) or not wonder.newer(current, version):
            continue
        try:
            if not _plain(folder, directory=True) or in_use(folder):
                continue
            marker = folder / 'builder_update_target.txt'
            if marker.exists():
                if not _plain(marker) or Path(marker.read_text(encoding='utf-8')).resolve() != target:
                    continue
            elif now - folder.stat().st_mtime < 600:
                # A different old Builder may be between unpacking and starting its installer.
                continue
            present, subdirs = _staged_files(folder)
            required = {'WondershotBuilder.exe', 'WondershotBuilder.dll', 'builder_version.txt', 'tools/version.txt',
                        'tools/python/python.exe', 'tools/nx2/make_wonder.py'}
            if not required <= present or not present <= files | extras or not subdirs <= dirs:
                continue
            if (wonder.builder_release(str(folder)) == version
                    and wonder.installed_version(str(folder / 'tools')) == version):
                shutil.rmtree(folder)
        except (OSError, ValueError):
            pass  # Locked, modified or unfamiliar copies are not safe to clear.


def _builder_processes(root):
    """Use Windows executable paths, not process names, to find any live staged Builder."""
    import json
    shell = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32/WindowsPowerShell/v1.0/powershell.exe'
    result = subprocess.run([str(shell), '-NoProfile', '-NonInteractive', '-Command',
                            '[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false); '
                            '@(Get-Process -Name WondershotBuilder,python,pythonw,wonder -ErrorAction SilentlyContinue | '
                            'ForEach-Object { $_.Path } | Where-Object { $_ }) | ConvertTo-Json -Compress'],
                            creationflags=subprocess.CREATE_NO_WINDOW, capture_output=True, text=True,
                            encoding='utf-8', errors='strict', check=True, timeout=10)
    values = json.loads(result.stdout) if result.stdout.strip() else []
    return [p for s in (values if isinstance(values, list) else [values])
            if s and root in (p := Path(s).resolve()).parents]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--target', required=True)
    parser.add_argument('--wait-pid', type=int, required=True)
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[2]
    target = Path(args.target).resolve()
    try:
        with subprocess.Popen([str(source / 'WondershotBuilder.exe'), '--update-progress'],
                              stdin=subprocess.PIPE, text=True) as viewer:
            def report(percent):
                try:
                    viewer.stdin.write(str(percent) + '\n')
                    viewer.stdin.flush()
                except OSError:
                    pass
            try:
                wait_for_exit(args.wait_pid)
                exe = replace_files(source, target, report)
            finally:
                try:
                    viewer.stdin.close()
                except OSError:
                    pass
                viewer.stdin = None
        try:
            active = _builder_processes(source.parent)
            prune_old_downloads(source, target, lambda folder: any(folder in path.parents for path in active))
        except (OSError, ValueError, subprocess.SubprocessError):
            pass  # A cleanup problem must not prevent the updated Builder from reopening.
        # The reopened Builder removes this temporary download after we exit.
        (source / 'builder_update_target.txt').write_text(str(target), encoding='utf-8')
        subprocess.Popen([str(exe), '--cleanup-builder-update', str(source), str(os.getpid())], cwd=target)
    except Exception as error:
        log = source / 'builder-update.log'
        log.write_text(traceback.format_exc(), encoding='utf-8')
        ctypes.windll.user32.MessageBoxW(None, f'The Builder update could not be completed.\n\n{error}\n\nDetails: {log}',
                                        'Wondershot Builder', 0x10)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
