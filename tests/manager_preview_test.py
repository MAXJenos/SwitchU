"""Exercise the actual Tk preview widgets without a device or network."""
import ftplib
import io
from pathlib import Path
import runpy
import tempfile
import threading
import time
from PIL import Image

lib = runpy.run_path(str(Path(__file__).resolve().parents[1]/'pc-tool'/'SwitchU-PC-Manager.py'))
tid = '0123456789ABCDEF'
root = 'config/SwitchU/steamgriddb'
files = lib['FILES']
keys = {(tid, k) for k in files}


def picture(color, fmt='PNG'):
    buf = io.BytesIO()
    Image.new('RGB', (240, 115), color).save(buf, fmt)
    return buf.getvalue()


class USB(lib['Mtp']):
    def __init__(self):
        self.images = {f: picture('blue', 'JPEG' if k == 'icon' else 'PNG') for k, f in files.items()}
        self.reads = []

    def _ensure(self):
        return True

    def _call(self, action, path, local=None, timeout=None):
        if action == 'list':
            if path == root:
                return {'name': tid, 'dir': True}
            assert path == root+'/'+tid
            return [{'name': name, 'dir': False} for name in self.images]
        assert action == 'get'
        name = path.rsplit('/', 1)[-1]
        if path.startswith(root+'/'+tid+'/'):
            self.reads.append(name)
            Path(local).write_bytes(self.images[name])
        else:
            Path(local).write_bytes(b'{}')


class FTP(lib['Ftp']):
    def __init__(self):
        self.root = ''
        self.f = self
        self.lock = threading.Lock()
        self.reads = []

    def retrlines(self, cmd, emit):
        assert cmd == 'LIST -R /'+root
        for f in files.values():
            emit('-rw-r--r-- 1 owner group 123 Jan 01 00:00 '+tid+'/'+f)

    def retrbinary(self, cmd, emit):
        if '/steamgriddb/' not in cmd:
            emit(b'{}')
            return
        self.reads.append(cmd)
        if cmd.startswith('THUMB ') and cmd.endswith('/hero.img'):
            raise ftplib.error_perm('550 Thumb failed')
        emit(picture('green'))


def run():
    app = lib['App']()
    app.withdraw()
    app.apps = [(tid, 'Preview')]
    app.sel = tid
    app.collapsed_pages = set()
    app.m = usb = USB()
    app.scan_existing_async()
    deadline = time.monotonic()+12
    stage = 0
    errors = []

    def check():
        nonlocal stage
        try:
            assert time.monotonic() < deadline, (stage, app.existing, app.thumb_pending, app.thumb_photos.keys())
            key = (tid, 'hero')
            if stage == 1 and key in app.strip_labels and app.strip_labels[key]['text'] == '读取失败':
                assert not app.thumb_pending
                usb.images['hero.img'] = picture('red')
                app.rescan()
                stage = 2
            elif set(app.thumb_photos) == keys and set(app.strip_labels) == keys:
                for k in keys:
                    for label in (app.row_thumb_labels[k][0], app.strip_labels[k]):
                        assert str(label['image']) in app.image_names() and not label['text']
                if stage == 0:
                    assert sorted(usb.reads) == sorted(files.values()), usb.reads
                    app.toggle_page(0)
                    app.toggle_page(0)
                    app.show_current()
                    assert len(usb.reads) == 6 and not app.thumb_pending
                    usb.images['hero.img'] = b'broken'
                    app.invalidate_thumb(*key)
                    app.update_row(tid)
                    app.show_current()
                    stage = 1
                elif stage == 2:
                    assert app.thumb_photos[key][1].getpixel((0,0))[:3] == (255,0,0)
                    app.m = FTP()
                    app.rescan()
                    stage = 3
                elif stage == 3:
                    assert len(app.m.reads) == 7 and any(c.startswith('RETR ') for c in app.m.reads)
                    assert app.thumb_photos[key][1].getpixel((0,0))[:3] == (0,128,0)
                    stage = 4
                    app.quit()
                    return
            app.after(30, check)
        except Exception as exc:
            errors.append(exc)
            app.quit()
    app.after(30, check)
    app.mainloop()
    app.destroy()
    if errors:
        raise errors[0]
    assert stage == 4
    print('MTP + FTP: all six list and detail previews, shared reads, cache, failure and refresh OK')


with tempfile.TemporaryDirectory() as cache:
    lib['local_thumb_path'].__globals__['THUMB_DIR'] = cache
    run()
