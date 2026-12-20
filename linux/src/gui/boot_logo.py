#!/usr/bin/python3 -I
"""Lenovo Logo DIY. Fixed ESP location and firmware variables only."""
import binascii
import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile

INFO = 'LBLDESP-871455d0-5576-4fb8-9865-af0824463b9e'
CHECK = 'LBLDVC-871455d1-5576-4fb8-9865-af0824463c9f'
SHA = 0x20003
LIMIT = 16 * 1024 * 1024


def require(condition, message):
    if not condition:
        raise ValueError(message)


def checksum(version, image):
    if not image:
        return bytes(32)
    if version == SHA:
        return hashlib.sha256(image).digest()
    return struct.pack('<I', binascii.crc32(image)) + bytes(28)


def atomic(path, image):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        name = Path(tmp.name)
        try:
            tmp.write(image)
            tmp.flush()
            os.fsync(tmp.fileno())
            tmp.close()
            require(name.read_bytes() == image, '徽标文件回读失败')
            os.replace(name, path)
        finally:
            name.unlink(missing_ok=True)


def variable(path, data):
    # efivarfs requires the attributes and data in a single write.
    fd = os.open(path, os.O_WRONLY | os.O_NOFOLLOW)
    try:
        require(os.write(fd, data) == len(data), '固件变量写入不完整')
    finally:
        os.close(fd)
    require(path.read_bytes() == data, '固件变量校验失败')


def change(variables, directory, image):
    info, check = variables / INFO, variables / CHECK
    raw, digest = info.read_bytes(), check.read_bytes()
    flags, enabled, w, h, formats = struct.unpack('<IBiiB', raw)
    attr, version, oldhash, padding = struct.unpack('<II32s4s', digest)
    require(flags == attr == 7 and enabled in (0, 1) and 0 < version <= SHA, '不支持的固件协议')
    require(0 < w <= 8192 and 0 < h <= 8192 and formats & 16, '固件不支持 BMP')
    if image:
        expected = ((w*3 + 3) & ~3) * h + 54
        require(len(image) == expected and len(image) <= LIMIT, '图像大小不匹配')
        header = struct.unpack_from('<2sI4xIIiiHHI', image)
        require(header == (b'BM', expected, 54, 40, w, h, 1, 24, 0), '需要匹配分辨率的 24 位 BMP')
    directory.mkdir(parents=True, exist_ok=True)
    dest = directory / f'mylogo_{w}x{h}.bmp'
    require(all(p == dest for p in directory.iterdir()), '已有其他格式的徽标，请先通过原工具还原')
    require(not dest.exists() or (dest.is_file() and dest.stat().st_size <= LIMIT), '原徽标异常')
    previous = dest.read_bytes() if dest.exists() else None
    require((not enabled and previous is None) or
            (enabled and previous and oldhash == checksum(version, previous)), '现有徽标校验失败')
    if previous == image:
        return
    updated = struct.pack('<II32s4s', attr, version, checksum(version, image), padding)
    state = raw[:4] + bytes([int(bool(image))]) + raw[5:]
    try:
        if image:
            atomic(dest, image)
        if enabled and not image:
            variable(info, state)
        variable(check, updated)
        if not enabled and image:
            variable(info, state)
        if not image:
            dest.unlink()
    except Exception as exc:
        errors = []
        for path, data in ((dest, previous), (check, digest), (info, raw)):
            try:
                if data is None:
                    path.unlink(missing_ok=True)
                elif not path.exists() or path.read_bytes() != data:
                    (atomic if path == dest else variable)(path, data)
            except Exception as restore:
                errors.append(str(restore))
        if errors:
            raise RuntimeError('未能确认回滚，请检查固件设置。' + str(errors)) from exc
        raise


def main():
    require(os.geteuid() == 0 and sys.argv[1:] in (['set'], ['reset']), '需要管理员授权')
    require(Path('/sys/class/dmi/id/sys_vendor').read_text().strip().upper() == 'LENOVO', '不支持的设备')
    variables = Path('/sys/firmware/efi/efivars')
    esp = Path('/boot/efi')
    mounts = {p[1]: p[2] for p in (line.split() for line in Path('/proc/mounts').read_text().splitlines())}
    require(mounts.get(str(esp)) == 'vfat' and mounts.get(str(variables)) == 'efivarfs', '需要已挂载的 EFI 分区和 efivarfs')
    require((esp/'EFI').is_dir() and esp.stat().st_uid == 0 and not esp.stat().st_mode & 0o022, 'EFI 挂载权限异常')
    directory = esp/'EFI/Lenovo/Logo'
    for part in [directory, directory.parent, directory.parent.parent]:
        if part.exists():
            require(part.stat().st_dev == esp.stat().st_dev and part.resolve() == part, 'EFI 路径异常')
    image = None
    if sys.argv[1] == 'set':
        image = sys.stdin.buffer.read(LIMIT + 1)
        require(image and len(image) <= LIMIT, '图像无效')
    change(variables, directory, image)


if __name__ == '__main__':
    try:
        main()
    except Exception as exc:
        sys.exit(str(exc))
