#!/usr/bin/env python3

import sys, platform, subprocess
import pywind.lib.sys_build as sys_build


def remove_file(files: list, filename: str):
    results = []

    for x in files:
        p = x.find(filename)
        if p < 0: results.append(x)

    return results


def build(base_dir, my_dir, cflags, debug=True):
    files = sys_build.get_c_files("%s/src" % my_dir)
    files += sys_build.get_c_files("%s/pywind/clib/ev" % base_dir)

    if platform.system().lower() == "linux":
        files = remove_file(files, "ev_kqueue.c")

    files += sys_build.get_c_files("%s/pywind/clib" % base_dir)

    if sys.platform.startswith("linux"):
        files += [
            "%s/pywind/clib/netif/linux_tuntap.c" % base_dir,
            "%s/pywind/clib/netif/linux_hwinfo.c" % base_dir,
        ]
    else:
        files += [
            "%s/pywind/clib/netif/freebsd_tuntap.c" % base_dir,
            "%s/pywind/clib/netif/freebsd_hwinfo.c" % base_dir,
        ]

    cflags += " -std=gnu11 -DEXT_TIME"

    if debug:
        cflags += " -D DEBUG -D _GNU_SOURCE"
    else:
        cflags += " -Wall -D _GNU_SOURCE"

    # sys_build.do_compile(file, "%s/pylib/router.so" % my_dir, cflags, is_shared=True)
    sys_build.do_compile(files, "%s/ixc_router_core" % my_dir, cflags)


def install(root_dir, install_root_dir: str, name: str):
    path = "%s/%s" % (install_root_dir, name)
    cmds = [
        "mkdir -p %s/%s" % (install_root_dir, name,),
        "cp -r %s/%s/* %s" % (root_dir, name, path),
        "rm -rf %s/src" % path,
        "rm %s/make.py" % path,
    ]
    for cmd in cmds: subprocess.call(cmd, shell=True)
