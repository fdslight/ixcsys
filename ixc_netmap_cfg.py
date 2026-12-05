#!/usr/bin/env python3
# 此脚本用于netmap配置
import os.path
import sys, subprocess

# 标志文件路径
FILE_PATH = "/opt/ixcsys/wan_netmap_mode"


def __generate_netmap_kernel_info():
    r = subprocess.run("uname -r", capture_output=True, shell=True)
    cur_kernel = r.stdout.decode()
    with open(FILE_PATH, "w") as f:
        f.write(cur_kernel)
    f.close()


def disable_netmap():
    if os.path.isfile(FILE_PATH): os.remove(FILE_PATH)
    print("netmap disabled,please restart router software")


def enable_netmap():
    __generate_netmap_kernel_info()
    print("netmap enabled,please restart router software")


def main():
    helper = """
    enable      enable netmap support
    disable     disable netmap support
    """
    if sys.argv[1] not in ["enable", "disable"]:
        print(helper)
        return
    if sys.argv[1] == "enable":
        enable_netmap()
    else:
        disable_netmap()


if __name__ == "__main__": main()
