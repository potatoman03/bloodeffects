#!/usr/bin/env python3
"""Measure a Mac process and descendants without relying on psutil.
Run in a scratch directory. The worker cannot overwrite the CSV or report.
This does not measure memory in unrelated system services or GPU allocations."""
import argparse
import csv
import ctypes as C
import datetime
import json
import os
import pathlib
import signal
import subprocess
import time
import sys
import platform

LIB = C.CDLL("/usr/lib/libproc.dylib", use_errno=True)
LIB.proc_pid_rusage.argtypes = [C.c_int,C.c_int,C.c_void_p]
LIB.proc_pid_rusage.restype = C.c_int
LIB.proc_listchildpids.argtypes = [C.c_int,C.c_void_p,C.c_int]
LIB.proc_listchildpids.restype = C.c_int


def children(pid):
    # proc_listchildpids takes bytes of capacity but returns a PID count.
    size = 128
    while True:
        buf = (C.c_int * size)()
        n = LIB.proc_listchildpids(pid,buf,C.sizeof(buf))
        if n < 0:
            return []
        if n < size:
            return [v for v in buf[:n] if v > 0]
        size *= 2
        if size > 65536:
            raise RuntimeError("Unexpected child process count")


def read(pid, disk=None):
    # rusage_info_v4 starts with a 16-byte UUID. The struct offsets below
    # include the UUID as two slots. Verified against Darwin sys/resource.h.
    data = (C.c_uint64 * 64)()
    if LIB.proc_pid_rusage(pid,4,data) != 0:
        return None
    if disk is not None:
        # Cumulative counters since process creation, recorded once per identity.
        # Preserve the last observed count when a child exits. Do not add the
        # parent's separate child-time summary. Verify offsets with Storage.c.
        key=(pid,data[10])
        prior=disk.get(key,(0,0,0))
        disk[key]=tuple(max(prior[j],data[i]) for j,i in enumerate((18,19,29)))
    return (data[8], data[9], data[30])


def sample(root, disk=None):
    todo = [root]
    seen = set()
    main = None
    rss = phys = n = 0
    while todo:
        pid = todo.pop()
        if pid in seen:
            continue
        seen.add(pid)
        metrics = read(pid, disk)
        if metrics is None:
            continue
        n += 1
        if pid == root:
            main = metrics
        rss += metrics[0]
        phys += metrics[1]
        todo.extend(children(pid))
    if not main:
        return None
    row=(n,rss,phys,*main)
    if disk is not None:
        row+=tuple(sum(x[i] for x in disk.values()) for i in range(3))
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=pathlib.Path,help="new .csv trace path")
    parser.add_argument("cmd",nargs=argparse.REMAINDER)
    args = parser.parse_args()
    args.cmd = args.cmd[1:] if args.cmd and args.cmd[0]=="--" else args.cmd
    if not args.cmd or args.output.suffix != ".csv":
        parser.error("Usage: measure.py run.csv -- COMMAND [ARG ...]")
    report = args.output.with_suffix(".json")
    if args.output.exists() or report.exists():
        parser.error("Use a new filename.")
    cols = ["processes","tree_rss","tree_footprint","main_rss","main_footprint","main_lifetime_footprint"]
    counters = {} if os.environ.get('BLOOD_BENCH_DISK')=='1' else None
    if counters is not None:
        cols+=['disk_read','disk_write','logical_write']
    peak = [0]*len(cols)
    total = 0
    with args.output.open("x",newline="") as f:
        write = csv.writer(f)
        write.writerow(["elapsed_s","epoch_s"]+cols)
        epoch = time.time()
        start = time.perf_counter()
        child = subprocess.Popen(args.cmd,stdin=subprocess.DEVNULL)
        try:
            while child.poll() is None:
                tick=time.perf_counter()
                row=sample(child.pid,counters)
                if row is not None:
                    write.writerow([round(tick-start,6),round(time.time(),6),*row])
                    peak=[max(x,y) for x,y in zip(row,peak)]
                    total+=1
                delay=.01 - (time.perf_counter()-tick)
                if delay>0:
                    try:
                        child.wait(timeout=delay)
                    except subprocess.TimeoutExpired:
                        pass
        except BaseException:
            child.terminate()
            try:
                child.wait(timeout=10)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
            raise
        duration=time.perf_counter()-start
    data={"worker":pathlib.Path(args.cmd[0]).name,"returncode":child.returncode,
          "started":datetime.datetime.fromtimestamp(epoch,datetime.timezone.utc).isoformat(),
          "macos":platform.mac_ver()[0],"samples":total,"wall_seconds":round(duration,6),
          "peak":dict(zip(cols,peak)),"units":"bytes except process count",
          "scope":"Main process and descendants sampled every 10 ms. Shared pages may count twice. Excludes external services."}
    if counters is not None:
        data['disk_scope']='Sum of the largest sampled Darwin disk and logical write counters per observed process. Includes metadata and non-media I/O. Short-lived processes and activity after the last poll may be missed.'
    with report.open("x") as f:
        json.dump(data,f,indent=2)
        f.write("\n")
    print(json.dumps(data),file=sys.stderr)
    sys.exit(child.returncode if total else 125)

if __name__=="__main__":
    main()

