import os
import sys, importlib.util, time
spec = importlib.util.spec_from_file_location("dump", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "bt-backplane", "dump.py"))
d = importlib.util.module_from_spec(spec); spec.loader.exec_module(d)
l = d.Link(pid=0x0009)
l.drain(0.5, 5)
for c in sys.argv[2:]:
    l.send(c); end = time.time() + float(sys.argv[1])
    while time.time() < end:
        t = l.read_some(200).decode("ascii", "replace")
        if t: print(t.replace("\\r\\n", "\n"), end="")
    time.sleep(0.3)
l.close()
