#!/usr/bin/env python3
import struct, sys

sys.path.append("../../")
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


class ieee1905_1_error(Exception):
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

    def build(self, dst: bytes, src: bytes, msg_type: int, msg_id: int, relay: bool):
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
            tt = b"".join([dst, src, struct.pack("!H", 0x893a), header, t])
            results.append(tt)
            data_length = data_length - len(t)

        self.__list = []
        return results

    def build2(self, dst: str, src: str, msg_type: int, msg_id: int, relay: bool):
        byte_src = netutils.str_hwaddr_to_bytes(src)
        byte_dst = netutils.str_hwaddr_to_bytes(dst)

        return self.build(byte_dst, byte_src, msg_type, msg_id, relay)


class parser(ieee1905_1):
    __packets = None

    def __init__(self):
        self.__packets = {}

    def __parse_tlv_format(self, byte_data: bytes):
        tlv_results = []
        while True:
            if len(byte_data) < 3:
                raise ieee1905_1_error("wrong ieee tlv format")
            _type, length = struct.unpack("!BH", byte_data[0:3])
            if _type == 0 and length != 0:
                raise ieee1905_1_error("wrong ieee tlv format for end")
            if _type == 0 and length == 0:
                break
            byte_data = byte_data[3:]
            value = byte_data[0:length]
            byte_data = byte_data[length:]
            tlv_results.append((_type, value,))
        return tlv_results

    def parse(self, byte_data: str):
        if len(byte_data) < 22: return
        dst_byte, src_byte, ether_type = struct.unpack("!6s6sH", byte_data[0:14])
        byte_data = byte_data[14:]
        ver, _, _type, msg_id, frag_id, flags, = struct.unpack("!BBHHBB", byte_data[0:8])
        byte_data = byte_data[8:]
        if ver != 0: return

        if frag_id == 0x00 and flags & 0b_1000_0000 == 0b_1000_0000:
            tlv = self.__parse_tlv_format(byte_data)
            rs = (dst_byte, src_byte, _type, msg_id, flags & 0b_0100_0000 == 0b_0100_0000, tlv)
            return rs

        return None

    def get_tlv_value(self, _type, tlvs: list):
        r = None
        for _t, v in tlvs:
            if _t == _type:
                r = v
                break
            ''''''
        return r


import socket

sock = socket.socket(
    socket.AF_PACKET,
    socket.SOCK_RAW,
    socket.htons(0x893A)
)
p = parser()
sock.bind(("enp0s4", 0))
while True:
    packet, addr = sock.recvfrom(65535)
    r = p.parse(packet)
    if r[2] != 0x0007: continue
    al_mac = p.get_tlv_value(0x01, r[5])
    b = builder()
    b.add_multi_tlv([
        (0x01, netutils.str_hwaddr_to_bytes("6c:3c:8c:7c:b6:38")),
        (15,bytes([0x00])),
        (16,bytes([0x00])),
        (0x80,bytes([0x01,0x00])),
    ])
    sent=b.build(al_mac,netutils.str_hwaddr_to_bytes("6c:3c:8c:7c:b6:38"), 0x0008, r[3], False)
    sock.send(sent[0])
    print("Send")
