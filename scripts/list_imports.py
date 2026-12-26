#!/usr/bin/env python3
"""list_imports.py ELF HEADER: writes the system modules and functions the ELF needs to start."""
import re, subprocess, sys

dyn = subprocess.run(["llvm-readelf-18", "-d", "--dyn-syms", "-W", sys.argv[1]], check=True, capture_output=True, text=True).stdout
libs = re.findall(r"\(NEEDED\).*\[(.+?)\]", dyn)
# weak symbols may be absent, the SDK skips them
names = sorted(set(re.findall(r"\bGLOBAL\s+\w+\s+UND\s+(\w+)", dyn)))
if not libs or len(names) < 50: sys.exit("no imports found in " + sys.argv[1])
def array(name, items): return "static const char *const %s[] = {\n%s};\n" % (name, "".join('    "%s",\n' % i for i in items))
open(sys.argv[2], "w", newline="\n").write(array("k_libs", libs) + array("k_imports", names))
