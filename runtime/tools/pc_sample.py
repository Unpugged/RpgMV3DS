"""Samples where the 3DS CPU is, through Azahar's GDB stub, and prints the hottest functions.
   python pc_sample.py <elf> [--port 24689] [--seconds 30] [--wait-log <file> <text>]
Azahar must be started with -g <port> (run_azahar.ps1 -Gdb <port>). Each sample stops the CPU, reads
the PC and the link register, and lets it run again."""
import argparse, bisect, collections, os, socket, subprocess, sys, time

def checksum(data): return '%02x' % (sum(data.encode()) & 0xFF)

class Gdb:
    def __init__(self, port):
        for _ in range(100):
            try:
                self.s = socket.create_connection(('127.0.0.1', port), timeout=10); break
            except OSError: time.sleep(0.5)
        else: sys.exit('no GDB stub on port %d' % port)
        self.buf = b''
    def send(self, pkt):
        self.s.sendall(('$%s#%s' % (pkt, checksum(pkt))).encode())
    def recv(self):
        while True:
            i = self.buf.find(b'$')
            if i >= 0:
                j = self.buf.find(b'#', i)
                if j >= 0 and len(self.buf) >= j + 3:
                    pkt = self.buf[i + 1:j].decode(errors='replace')
                    self.buf = self.buf[j + 3:]
                    self.s.sendall(b'+')
                    return pkt
            d = self.s.recv(65536)
            if not d: raise EOFError
            self.buf += d
    def cmd(self, pkt):
        self.send(pkt); return self.recv()

def le32(hexs): return int.from_bytes(bytes.fromhex(hexs), 'little')

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('elf'); ap.add_argument('--port', type=int, default=24689)
    ap.add_argument('--seconds', type=float, default=30); ap.add_argument('--interval', type=float, default=0.02)
    ap.add_argument('--wait-log', nargs=2)
    ap.add_argument('--lines', type=int, default=0, help='also show the N hottest source lines')
    a = ap.parse_args()
    nm = os.path.join(os.environ.get('DEVKITARM', ''), 'bin', 'arm-none-eabi-nm.exe')
    if not os.path.exists(nm): nm = r'C:\Modding\3ds\devkitPro\devkitARM\bin\arm-none-eabi-nm.exe'
    syms = []
    for line in subprocess.run([nm, '-n', '-C', a.elf], capture_output=True, text=True).stdout.splitlines():
        f = line.split(None, 2)
        if len(f) == 3 and f[1] in 'tTwW': syms.append((int(f[0], 16), f[2]))
    addrs = [x for x, _ in syms]
    def name(pc):
        i = bisect.bisect_right(addrs, pc) - 1
        return syms[i][1] if i >= 0 else '?'
    g = Gdb(a.port)
    print('stop reason:', g.cmd('?'))   # the handshake a debugger starts with
    g.send('c')                          # the stub waits for this before the game runs
    if a.wait_log:
        path, text = a.wait_log
        give_up = time.time() + 300
        while not (os.path.exists(path) and text in open(path, errors='replace').read()):
            if time.time() > give_up: sys.exit('timed out waiting for the log line')
            time.sleep(0.5)
    self_ = collections.Counter(); callers = collections.Counter(); pcs = collections.Counter(); n = 0
    end = time.time() + a.seconds
    while time.time() < end:
        time.sleep(a.interval)
        g.s.sendall(b'\x03')
        while True:
            r = g.recv()
            if r and r[0] in 'ST': break
        regs = g.cmd('g')
        pc, lr = le32(regs[15 * 8:16 * 8]), le32(regs[14 * 8:15 * 8])
        f = name(pc); self_[f] += 1; pcs[pc] += 1; callers[f + '  <-  ' + name(lr)] += 1; n += 1
        g.send('c')
    print('%d samples' % n)
    for f, c in self_.most_common(30): print('%5.1f%%  %s' % (100.0 * c / n, f))
    print('\nwith the caller (from the link register):')
    for f, c in callers.most_common(20): print('%5.1f%%  %s' % (100.0 * c / n, f))
    if a.lines:
        a2l = nm.replace('-nm.exe', '-addr2line.exe')
        lines = collections.Counter()
        top = [pc for pc, _ in pcs.most_common(400)]
        out = subprocess.run([a2l, '-e', a.elf] + ['%x' % pc for pc in top], capture_output=True, text=True).stdout.splitlines()
        for pc, where in zip(top, out): lines[os.path.basename(where.split(' ')[0])] += pcs[pc]
        print('\nby source line:')
        for l, c in lines.most_common(a.lines): print('%5.1f%%  %s' % (100.0 * c / n, l))
    g.s.close()

main()
