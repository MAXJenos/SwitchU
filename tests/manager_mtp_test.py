"""MTP reads must not launch an interactive shell copy or restart a timed-out session."""
import io
from pathlib import Path
import queue
import runpy
import subprocess
import tempfile
import threading

lib = runpy.run_path(str(Path(__file__).resolve().parents[1]/'pc-tool'/'SwitchU-PC-Manager.py'))
worker = lib['PS_WORKER']
assert '.CopyHere(' not in worker and '::ReadStream(' in worker


class HungBridge:
    def __init__(self):
        self.stdin = io.BytesIO()
        self.killed = False

    def poll(self):
        return -1 if self.killed else None

    def kill(self):
        self.killed = True


m = object.__new__(lib['Mtp'])
m.lock = threading.Lock()
m.alive = True
m.seq = 0
m.proc = HungBridge()
m.qq = queue.Queue()
try:
    m._call('get', 'missing.img', timeout=0.01)
    raise AssertionError('timeout expected')
except TimeoutError:
    assert m.proc.killed and not m.lock.locked()
    assert m.read_thumb('queued.img') is None and m.seq == 1

# Simulate the different display and physical names returned by Windows
# when known file extensions are hidden. No access to a real MTP device.
check = r'''
$item = [PSCustomObject]@{ Name='settings.json'; Size=0; IsFolder=$false }
$item | Add-Member -MemberType ScriptMethod -Name ExtendedProperty -Value {
    param($key)
    if ($key -eq 'System.FileName') { return 'settings.json.bak' }
    if ($key -eq 'System.Size') { return 4963 }
}
if ((Get-NameOf $item) -ne 'settings.json.bak') { throw 'Hidden extension' }
if ((Get-SizeOf $item) -ne 4963) { throw 'Hidden length' }
'''
with tempfile.TemporaryDirectory() as temp:
    script = Path(temp)/'test.ps1'
    script.write_text(worker.split('while ($true) {',1)[0]+check,encoding='utf-8-sig')
    subprocess.run(['powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',str(script)],
                   check=True, timeout=25)
print('USB bridge compiled, physical names, lengths and stalled transfer cancellation OK')
