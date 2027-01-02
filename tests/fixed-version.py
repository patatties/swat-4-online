"""Read both built PEs as data. Mirrors publisher2 versions(), not signature checks."""
import ctypes as c
from pathlib import Path
import sys


def check(path, expected, role):
    api = c.windll.version
    name = str(path.resolve(strict=True))
    size = api.GetFileVersionInfoSizeW(name, None)
    if not 0 < size <= 1048576:
        raise ValueError('missing or oversized VERSIONINFO')
    data = c.create_string_buffer(size)
    info, length = c.POINTER(c.c_uint32)(), c.c_uint()
    if not (api.GetFileVersionInfoW(name, 0, size, data) and
            api.VerQueryValueW(data, '\\', c.byref(info), c.byref(length)) and
            length.value >= 52 and info[0] == 0xFEEF04BD):
        raise ValueError('invalid VS_FIXEDFILEINFO')
    def version(i):
        return '.'.join(str(n) for v in info[i:i+2] for n in (v >> 16, v & 65535))
    file, product = version(2), version(4)
    print(f'{path.name}: FileVersion={file} ProductVersion={product} FileType={info[9]}', flush=True)
    if file != expected + '.0' or product != file or info[9] != role:
        raise ValueError('unexpected fixed version or file type')


if __name__ == '__main__':
    target = Path(sys.argv[1])
    expected = (Path(__file__).resolve().parents[1] / 'VERSION').read_text().strip()
    for filename, role in [('SWAT 4.exe', 1), ('swat4online.dll', 2)]:
        try:
            check(target / filename, expected, role)
        except ValueError as error:
            sys.exit(f'{filename}: {error}')
