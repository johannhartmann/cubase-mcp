"""Read-only Windows message-loop latency sampler (WM_NULL, no input or project changes).

Run against the same saved project and hardware, with no build running. This
measures message dispatch, not screen rendering or audio latency. Timeouts count
as failures, never as fast samples. No MCP calls are made during the measurement.
"""
import argparse, ctypes, json, time
from ctypes import wintypes
from pathlib import Path

def main():
    p=argparse.ArgumentParser(); p.add_argument('--pid',type=int,required=True); p.add_argument('--seconds',type=float,default=45); p.add_argument('--out',required=True); a=p.parse_args()
    if a.pid <= 0 or a.seconds <= 0:
        p.error('--pid and --seconds must be positive')
    u=ctypes.WinDLL('user32',use_last_error=True)
    callback=ctypes.WINFUNCTYPE(wintypes.BOOL,wintypes.HWND,wintypes.LPARAM)
    u.EnumWindows.argtypes=[callback,wintypes.LPARAM]
    u.GetWindowThreadProcessId.argtypes=[wintypes.HWND,ctypes.POINTER(wintypes.DWORD)]
    u.GetWindowTextW.argtypes=[wintypes.HWND,wintypes.LPWSTR,ctypes.c_int]
    u.SendMessageTimeoutW.argtypes=[wintypes.HWND,wintypes.UINT,wintypes.WPARAM,wintypes.LPARAM,wintypes.UINT,wintypes.UINT,ctypes.POINTER(ctypes.c_size_t)]
    u.SendMessageTimeoutW.restype=ctypes.c_size_t
    windows=[]
    @callback
    def enum(h,_):
        pid=wintypes.DWORD();u.GetWindowThreadProcessId(h,ctypes.byref(pid))
        if pid.value==a.pid:
            title=ctypes.create_unicode_buffer(1024);u.GetWindowTextW(h,title,1024)
            if 'Cubase' in title.value and ('Projekt' in title.value or 'Project' in title.value): windows.append(h)
        return True
    u.EnumWindows(enum,0)
    if len(windows)!=1: raise RuntimeError(f'Expected one Cubase project window, found {len(windows)}')
    samples=[]; failures=0; end=time.perf_counter()+a.seconds
    while time.perf_counter()<end:
        result=ctypes.c_size_t(); start=time.perf_counter()
        ok=u.SendMessageTimeoutW(windows[0],0,0,0,2,5000,ctypes.byref(result))
        ms=(time.perf_counter()-start)*1000
        samples.append(ms)
        failures+=not bool(ok)
        time.sleep(0.05)
    ordered=sorted(samples)
    q=lambda f: ordered[min(len(ordered)-1,int((len(ordered)-1)*f))]
    report={'method':'WM_NULL main-window roundtrip; no MCP calls during sampling','seconds':a.seconds,'samples':len(samples),'timeouts':failures,'p50_ms':q(.5),'p95_ms':q(.95),'p99_ms':q(.99),'max_ms':max(samples),'over_100ms':sum(x>100 for x in samples),'over_1000ms':sum(x>1000 for x in samples),'raw_ms':samples}
    Path(a.out).write_text(json.dumps(report,indent=2),encoding='utf-8');print(json.dumps({k:v for k,v in report.items() if k!='raw_ms'}))
if __name__=='__main__':main()
