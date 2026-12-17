#!/usr/bin/env python3
"""Send files to the Pico's SD card over USB serial (tools/upload.c firmware).

    python3 scripts/upload.py /dev/ttyACM0 put local.bin [/card/path] ...
    python3 scripts/upload.py /dev/ttyACM0 ls [/dir]
    python3 scripts/upload.py /dev/ttyACM0 rm /card/path
    python3 scripts/upload.py /dev/ttyACM0 df

`make upload FILES="a.bin b.bin"` flashes the firmware and puts each file in
the card's root directory.
"""
import os, sys, time, zlib, termios, fcntl, struct, select

CHUNK = 4096


class Pico:
    def __init__(self, dev):
        self.fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
        a = termios.tcgetattr(self.fd)
        a[0] = 0; a[1] = 0; a[3] = 0
        a[2] |= termios.CLOCAL | termios.CREAD
        a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        # DTR tells the firmware a terminal is there
        fcntl.ioctl(self.fd, termios.TIOCMBIS, struct.pack('I', 0x002 | 0x004))
        self.buf = b''

    def line(self, timeout=10.0):
        end = time.time() + timeout
        while b'\n' not in self.buf:
            left = end - time.time()
            if left <= 0:
                raise TimeoutError('no reply from the Pico')
            r, _, _ = select.select([self.fd], [], [], left)
            if r:
                self.buf += os.read(self.fd, 4096)
        line, self.buf = self.buf.split(b'\n', 1)
        return line.decode(errors='replace').strip()

    def send(self, data):
        view = memoryview(data)
        while view:
            n = os.write(self.fd, view)
            view = view[n:]

    def command(self, cmd, timeout=10.0):
        self.send(cmd.encode() + b'\n')
        return self.line(timeout)

    def sync(self):
        """Skip the banner and anything stale, until PING answers PONG."""
        for _ in range(10):
            try:
                self.send(b'\nPING\n')
                end = time.time() + 2
                while time.time() < end:
                    l = self.line(end - time.time())
                    if l.startswith('picovm upload:'):
                        sys.exit(l)
                    if l == 'PONG':
                        time.sleep(0.05)
                        termios.tcflush(self.fd, termios.TCIFLUSH)
                        self.buf = b''
                        return
            except TimeoutError:
                pass
        sys.exit('The Pico is not answering: is the upload firmware running? (make flash FW=upload)')


def put(p, local, remote):
    data = open(local, 'rb').read()
    r = p.command(f'PUT {len(data)} {remote}')
    if r != 'READY':
        sys.exit(f'{remote}: {r}')
    t0 = time.time()
    for off in range(0, len(data), CHUNK):
        p.send(data[off:off + CHUNK])
        r = p.line(30)
        if r != 'OK':
            sys.exit(f'\n{remote}: {r}')
        done = off + len(data[off:off + CHUNK])
        if (off // CHUNK) % 16 == 0 or done == len(data):
            rate = done / max(time.time() - t0, 1e-6) / 1024
            print(f'\r  {remote}: {done * 100 // max(len(data), 1):3d}%  {done // 1024} KB  {rate:.0f} KB/s', end='', flush=True)
    r = p.line(30)
    want = f'DONE {zlib.crc32(data) & 0xffffffff:08x}'
    if r != want:
        sys.exit(f'\n{remote}: CRC mismatch or error: got "{r}", expected "{want}"')
    print(f'\r  {remote}: {len(data)} bytes in {time.time() - t0:.1f} s, CRC32 ok' + ' ' * 20)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    p = Pico(sys.argv[1])
    p.sync()
    cmd, args = sys.argv[2], sys.argv[3:]
    if cmd == 'put':
        if not args:
            sys.exit('put: which files?')
        i = 0
        while i < len(args):
            local = args[i]
            remote = '/' + os.path.basename(local)
            if i + 1 < len(args) and args[i + 1].startswith('/') and not os.path.exists(args[i + 1]):
                remote = args[i + 1]
                i += 1
            put(p, local, remote)
            i += 1
    elif cmd == 'ls':
        p.send(f'LS {args[0] if args else ""}\n'.encode())
        while (l := p.line()) != 'END':
            if l.startswith('ERR'):
                sys.exit(l)
            kind, rest = l.split(' ', 1)
            if kind == 'D':
                print(f'{"<DIR>":>12}  {rest}')
            else:
                size, name = rest.split(' ', 1)
                print(f'{int(size):12d}  {name}')
    elif cmd == 'rm':
        for path in args:
            print(path, p.command(f'RM {path}'))
    elif cmd == 'df':
        r = p.command('DF')
        if not r.startswith('FREE'):
            sys.exit(r)
        _, free, total = r.split()
        print(f'{int(free) >> 20} MB free of {int(total) >> 20} MB')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
