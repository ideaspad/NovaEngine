"""CPU replay and optional exclusive-desktop screen proof for the Windows Starport pack.
The live mode creates one non-activating client, never enters the game or injects input.
"""
from pathlib import Path
import argparse
import ctypes as c
import hashlib
import json
import os
import struct
import sys
from ctypes import wintypes as w
from time import monotonic
from contextlib import contextmanager

ROOT = Path(__file__).resolve().parents[4]
W, H, D = 1080, 1800, 2
SIZE = W//D, H//D
DRIVER = ROOT/'tests/play/flow/render/gpu.py'
DESKTOP = ROOT/'tests/play/acceptance/desktop.py'
PLAN = (('all', 16), ('max', 128), ('restored', 16))


def guard(ok, why):
    if not ok:
        raise ValueError(why)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def disk(file):
    return sha(file.read_bytes())


def save(path, obj):
    with path.open('x', encoding='utf8') as f:
        json.dump(obj, f, indent=2, sort_keys=True)


def draw_rows(count):
    result = []
    for i in range(count):
        slot = i%16
        x = (slot%4)*(W//4)
        y = (slot//4)*(H//4)
        if i < 16:
            matrix = (W//4, 0, x, 0, H//4, y)
            tint = 0xffffffff
        else:
            matrix = (153.25, 12.5, x+i%17+.3, -17.5, 133.5, y+i%63+.1)
            tint = 0x794cce82
        result.append(struct.pack('<6f4I', *matrix, tint, i, slot, i+1))
    return b''.join(result)


def project(raw, px=0, py=0):
    guard(len(raw) == 4*W*H and px in (0, 1) and py in (0, 1), 'bad canvas')
    result=bytearray(SIZE[0]*SIZE[1]*3)
    for channel in range(3):
        source=raw[4*px+channel::4*D]
        result[channel::3]=b''.join(source[row*SIZE[0]:(row+1)*SIZE[0]] for row in range(py,H,D))
    return result


def ppm(image):
    return f'P6\n{SIZE[0]} {SIZE[1]}\n255\n'.encode('ascii')+image


def compare(raw,screen):
    expect=project(raw)
    guard(len(screen)==len(ppm(expect)) and screen.startswith(ppm(b'')),'screen shape')
    observed=screen[len(ppm(b'')):]
    if expect != observed:
        index = next(i for i, value in enumerate(observed) if value != expect[i])
        x, y = index // 3 % SIZE[0], index // (3 * SIZE[0])
        raise ValueError(f"client pixel ({x}, {y}) channel {index % 3} differs from the first texel")
    alternatives=[]
    for x,y in ((0,1),(1,0),(1,1)):
        wrong=project(raw,x,y)
        guard(wrong!=observed,'fixture is phase insensitive')
        alternatives.append(sha(wrong))
    return {'pixels':SIZE[0]*SIZE[1],'differences':0,'rgb':sha(expect),'rejectedPhaseRGB':alternatives}


def checked_build(build,pin):
    guard(disk(build/'build.json')==pin,'unexpected build')
    manifest=json.loads((build/'build.json').read_bytes())
    cfg=manifest['configuration']
    guard(manifest['backend'] == 'D3D12', 'wrong backend')
    guard((cfg['project'],cfg['profile'],cfg['width'],cfg['height'])==('starport','pack',W,H),'wrong fixture')
    app=build/'app'
    actual={p.relative_to(app).as_posix():disk(p) for p in app.rglob('*') if p.is_file()}
    guard(actual==manifest['files'],'wrong app files')
    guard(cfg['art']=='art' and disk(app/'art/delivery.json')==cfg['artPin'],'wrong art')
    guard(json.loads((app/'application.json').read_bytes())==cfg,'different config')
    return cfg,app


@contextmanager
def client(gpu):
    desktop=gpu._Desktop()
    user=c.WinDLL('user32',use_last_error=True)
    make=gpu._bind(user,'CreateWindowExW',w.HWND,w.DWORD,w.LPCWSTR,w.LPCWSTR,w.DWORD,
                   *[c.c_int]*4,w.HWND,w.HMENU,w.HINSTANCE,w.LPVOID)
    destroy=gpu._bind(user,'DestroyWindow',w.BOOL,w.HWND)
    peek=gpu._bind(user,'PeekMessageW',w.BOOL,c.POINTER(w.MSG),w.HWND,w.UINT,w.UINT,w.UINT)
    dispatch=gpu._bind(user,'DispatchMessageW',c.c_ssize_t,c.POINTER(w.MSG))
    original=gpu._ok(desktop.awareness(-4))
    stamp=desktop.input_stamp()
    hwnd=None
    try:
        area=w.RECT()
        gpu._ok(desktop.area(0x30,0,c.byref(area),0))
        guard(area.right-area.left>=SIZE[0] and area.bottom-area.top>=SIZE[1],'desktop too small')
        hwnd=gpu._ok(make(0x08000080,'STATIC','',0x80000100,area.left,area.top,*SIZE,None,None,None,None))
        gpu._ok(desktop.move(hwnd,None,area.left,area.top,*SIZE,0x250))
        origin=desktop.placement(hwnd,area,SIZE)
        gpu._ok(desktop.move(hwnd,None,*origin,*SIZE,0x250))
        def visible():
            msg=w.MSG()
            while peek(c.byref(msg),hwnd,0,0,1):
                guard(msg.message not in (0x10,0x02,0x12),'client interrupted')
                dispatch(c.byref(msg))
            guard(stamp is not None and stamp==desktop.input_stamp(),'interrupted by input')
            guard(desktop.owned(hwnd,os.getpid()) and desktop.foreground()!=hwnd and desktop.visible(hwnd)
                   and not desktop.iconic(hwnd) and desktop.geometry(hwnd)==(origin,SIZE),'unavailable client')
            desktop.unobscured(hwnd,origin,SIZE)
        def screen():
            visible()
            guard(desktop.flush()==0,'DWM flush failed')
            visible()
            _,bgra=desktop.pixels(origin,SIZE)
            visible()
            return gpu._ppm(SIZE,bgra)
        visible()
        yield hwnd,screen
    finally:
        if hwnd:
            gpu._ok(destroy(hwnd))
        gpu._ok(desktop.awareness(original))


def live(args):
    guard(os.name == "nt" and args.exclusive_desktop,'reserve the desktop and GPU before live mode')
    cfg,app=checked_build(args.build,args.pin)
    guard(not args.out.exists() and not args.out.is_relative_to(ROOT) and not args.out.is_relative_to(args.build),
          'use a fresh external output')
    args.out.mkdir(parents=True)
    os.environ.update(TEMP=str(args.out),TMP=str(args.out))
    sys.path.insert(0,str(DRIVER.parent))
    import gpu
    guard(Path(gpu.__file__)==DRIVER,'bad test client import')
    lib=gpu.bind(app/'NovaSurface.dll',False)
    report={'pack':args.pin,'surface':disk(app/'NovaSurface.dll'),'caseDriver':disk(DRIVER),'desktop':disk(DESKTOP),
            'script':disk(Path(__file__)),'canvas':[W,H],'client':list(SIZE),'phase':[0,0],'frames':[]}
    with client(gpu) as (hwnd,screen):
        def init(width,height):
            return lib.LiveOpen(hwnd,width,height,str(app/'art'),cfg['compatibility'].encode(),
                                cfg['artPin'].encode(),int(cfg['firstGuid'],16))
        try:
            # Reject a non-integer or asymmetric relationship, then retry using the exact target.
            checks=[]
            for width,height in [(W-1,H),(W,H*2)]:
                code=init(width,height)
                guard(code==803 and lib.ViewClose()==0,f'unexpected invalid grid status {code}')
                checks.append([width,height,code])
            report['rejectedGrids']=checks
            opened=init(W,H)
            guard(opened==0,f'LiveOpen failed {opened}')
            previous=0
            for name,count in PLAN:
                records=draw_rows(count)
                receipt=gpu.Receipt()
                framebuffer=c.create_string_buffer(W*H*4)
                result=lib.ViewDraw(records,count,framebuffer,len(framebuffer),c.byref(receipt))
                observed={k:getattr(receipt,k) for k,_ in receipt._fields_}
                save(args.out/(name+'.json'),{'code':result,'receipt':observed})
                guard(result==0 and receipt.completion>previous and receipt.frame==len(report['frames'])+1 and
                      receipt.device and receipt.epoch and receipt.vendor not in (0,0x1414) and receipt.adapter and
                      receipt.records==count and receipt.drawCalls and
                      receipt.submitted==receipt.readback==receipt.presented==1,f'ViewDraw failed {result}/{observed}')
                previous=receipt.completion
                raw=framebuffer.raw
                (args.out/(name+'.rgba')).write_bytes(raw)
                capture=screen()
                (args.out/(name+'.ppm')).write_bytes(capture)
                comparison=compare(raw,capture)
                row=dict(name=name,rows=sha(records),rgba=sha(raw),screen=sha(capture),receipt=observed,**comparison)
                report['frames'].append(row)
                print(name,comparison['pixels'],comparison['differences'],flush=True)
        finally:
            end=monotonic()+40
            status=lib.ViewClose()
            while status in (2301,2401) and monotonic()<end:
                status=lib.ViewClose()
            guard(status==0 and lib.ViewClose()==0,f'close failed {status}')
    checked_build(args.build,args.pin)
    save(args.out/'pixels.json',report)
    return replay(args,disk(args.out/'pixels.json'))


def check_receipt(meta, previous, number, count):
    row = meta['receipt']
    guard(meta['code'] == 0 and all(type(value) is int and value > 0 for value in row.values())
          and row['completion'] > previous and row['frame'] == number and row['device'] and row['epoch']
          and row['vendor'] != 0x1414 and row['adapter'] and row['records'] == count and row['drawCalls'] <= count
          and row['submitted'] == row['readback'] == row['presented'] == 1, 'bad GPU receipt')



def replay(args,pin):
    guard(pin and disk(args.out/'pixels.json')==pin,'unknown capture')
    _,app=checked_build(args.build,args.pin)
    data=json.loads((args.out/'pixels.json').read_bytes())
    guard((data['pack'],data['surface'],data['script'],data['caseDriver'],data['desktop'])==
          (args.pin,disk(app/'NovaSurface.dll'),disk(Path(__file__)),disk(DRIVER),disk(DESKTOP)),'identity mismatch')
    guard(data['rejectedGrids']==[[W-1,H,803],[W,H*2,803]],'missing grid rejection')
    guard(data['canvas']==[W,H] and data['client']==list(SIZE) and data['phase']==[0,0],'wrong geometry')
    previous=0
    for number,((name,count),row) in enumerate(zip(PLAN,data['frames'],strict=True),1):
        raw=(args.out/(name+'.rgba')).read_bytes()
        screen=(args.out/(name+'.ppm')).read_bytes()
        meta=json.loads((args.out/(name+'.json')).read_bytes())
        receipt=meta['receipt']
        check_receipt(meta, previous, number, count)
        previous=receipt['completion']
        expect=dict(name=name,rows=sha(draw_rows(count)),rgba=sha(raw),screen=sha(screen),
                    receipt=receipt,**compare(raw,screen))
        guard(expect==row,'mismatch in '+name)
    first,second,restored=data['frames']
    for digest in ('rgba','screen'):
        guard(first[digest]==restored[digest]!=second[digest],'static or unstable '+digest)
    return dict(pin=pin,pack=args.pin,frames=3,checked=3*SIZE[0]*SIZE[1],differences=0,rejectedPhases=9,
                displayTiming=None,opticalTiming=None)


def cpu(args):
    cfg,app=checked_build(args.build,args.pin)
    # Unique low coordinate bits distinguish each of the four phases even in a uniform area.
    row=bytes(range(256))*((W*4+255)//256)
    raw=b''.join(bytes((v+(q%2)*31)%256 for v in row[:W*4]) for q in range(2))*(H//2)
    independent=bytearray(W*H*3//4)
    for y in range(H//2):
        for x in range(W//2):
            start=4*(2*x+W*(2*y))
            dst=(y*(W//2)+x)*3
            independent[dst:dst+3]=raw[start:start+3]
    nominal=ppm(independent)
    facts=compare(raw,nominal)
    for wrong in (ppm(project(raw,1,0)), ppm(project(raw,0,1)), ppm(project(raw,1,1)),
                  nominal[:-1]+bytes([nominal[-1]^1])):
        try:
            compare(raw,wrong)
        except ValueError:
            continue
        raise ValueError('negative control accepted')
    guard(len(draw_rows(128))==5120 and len(draw_rows(16))==640,'wrong native inputs')
    return dict(ok=True,fixture='CPU-only',phaseAndLastPixelRejections=4,build=args.pin,**facts)


if __name__=='__main__':
    q=argparse.ArgumentParser(allow_abbrev=False)
    q.add_argument('mode',choices=['cpu','live','replay'])
    q.add_argument('--build',type=lambda p:Path(p).resolve(),required=True)
    q.add_argument('--pin',required=True)
    q.add_argument('--out',type=lambda p:Path(p).resolve())
    q.add_argument('--exclusive-desktop',action='store_true')
    q.add_argument('--pixels-pin')
    args=q.parse_args()
    if args.mode=='cpu':
        result=cpu(args)
    else:
        guard(args.out is not None,'external output required')
        result=live(args) if args.mode=='live' else replay(args, args.pixels_pin)
    print(json.dumps(result, sort_keys=True))
