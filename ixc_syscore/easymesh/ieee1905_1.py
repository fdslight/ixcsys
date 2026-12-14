#!/usr/bin/env python3
import struct

import pywind.lib.netutils as netutils

MSG_VERSION = 0

# message type
MSG_TYPE_TOPOLOGY_DISCOVERY = 0x0000
MSG_TYPE_TOPOLOGY_NOTIFICATION = 0x0001
MSG_TYPE_TOPOLOGY_QUERY = 0x0003
MSG_TYPE_VENDOR_SPEC = 0x0004
MSG_TYPE_LINK_METRIC_QUERY = 0x0005
MSG_TYPE_LINK_METRIC_RESP = 0x0006
MSG_TYPE_AP_AUTOCONF_SEARCH = 0x0007
MSG_TYPE_AP_AUTOCONF_RESP = 0x0008
MSG_TYPE_AP_AUTOCONF_WSC = 0x0009
MSG_TYPE_AP_AUTOCONF_RENEW = 0x000a
MSG_TYPE_PUSH_BTN_EVENT_NOTIFICATION = 0x000b
MSG_TYPE_PUSH_BTN_JOIN_NOTIFICATION = 0x000c

TLV_TYPE_END = 0
TLV_TYPE_AL_MAC = 1
TLV_TYPE_MAC = 2
TLV_TYPE_DEVICE_INFO = 3
TLV_TYPE_DEVICE_BR_CAP = 4
TLV_TYPE_VENDOR = 11


class ieee1905_1(object):
    pass


class builder(ieee1905_1):
    __list = None
    __slice_size = None

    def __init__(self):
        self.__slice_size = 1500
        self.__list = []

    def add_tlv(self, _type: int, value: bytes):
        if _type < 0 or _type > 255:
            raise ValueError("Wrong type value %s" % _type)
        length = len(value)
        if length > 0xffff: raise ValueError("value overflow,the length of max is 65535")
        v = struct.pack("!BH", _type, length)
        byte_data = v + value
        self.__list.append(byte_data)

    def add_multi_tlv(self, seq: list):
        for _type, value in seq:
            self.add_tlv(_type, value)
        ''''''

    def build(self, src: bytes, dst: bytes, msg_type: int, msg_id: int, relay: bool):
        results = []
        self.__list.append(bytes([0, 0, 0]))
        data = b"".join(self.__list)
        block_size = self.__slice_size - 14 - 8

        b = 0
        frag_id = 0
        data_length = len(data)
        while 1:
            if data_length == 0: break
            flags = 0
            if relay:
                flags = 0b_0100_0000
            if data_length <= block_size:
                flags = flags | 0b_1000_0000
            header = struct.pack("!BBHHBB", MSG_VERSION, 0, msg_type, msg_id, frag_id, flags)
            e = b + block_size
            t = data[b:e]
            b = e
            tt = b"".join([src, dst, struct.pack("!H", 0x893a), header, t])
            results.append(tt)
            data_length = data_length - block_size

        self.__list = []
        return results

    def build2(self, src: str, dst: str, msg_type: int, msg_id: int, relay: bool):
        byte_src = netutils.str_hwaddr_to_bytes(src)
        byte_dst = netutils.str_hwaddr_to_bytes(dst)

        return self.build(byte_src, byte_dst, msg_type, msg_id, relay)


class parser(ieee1905_1):
    __packets = None

    def __init__(self):
        self.__packets = {}

    def parse(self, byte_data: str):
        if len(byte_data) < 22: return
        src_byte, dst_byte, ether_type = struct.unpack("!6s6sH", byte_data[0:14])
        byte_data = byte_data[14:]
        ver, _, _type, msg_id, frag_id, flags, = struct.unpack("!BBHHBB", byte_data[0:8])
        byte_data = byte_data[8:]
        if ver != 0: return
