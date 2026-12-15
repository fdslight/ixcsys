#!/usr/bin/env python3
import struct, time, hashlib, hmac, os
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives import padding

import pywind.lib.netutils as netutils
import ixc_syslib.pylib.logging as logging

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

# WSC 规范定义的 1536-bit MODP Group (RFC 3526 Group 5) 素数 P 和生成元 G
WSC_DH_PRIME_HEX = (
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
    "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
    "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
    "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
    "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
    "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
    "670C354E4ABC9804F1746C08CA237327FFFFFFFFFFFFFFFF"
)

WSC_DH_P = int(WSC_DH_PRIME_HEX, 16)
WSC_DH_G = 2


def generate_dh_keypair():
    """生成 WSC 标准的 1536-bit DH 公私钥对 (192 字节)"""
    priv_bytes = os.urandom(192)
    priv_int = int.from_bytes(priv_bytes, "big")
    pub_int = pow(WSC_DH_G, priv_int, WSC_DH_P)
    pub_bytes = pub_int.to_bytes(192, "big")
    return priv_int, pub_bytes


def compute_dh_shared_secret(my_priv_int: int, peer_pub_bytes: bytes) -> bytes:
    """计算 DH 共享密钥 (192 字节大端序)"""
    peer_pub_int = int.from_bytes(peer_pub_bytes, "big")
    shared_int = pow(peer_pub_int, my_priv_int, WSC_DH_P)
    return shared_int.to_bytes(192, "big")


def wps_kdf(key: bytes, label: bytes, out_len: int) -> bytes:
    """WSC 标准密钥派生函数 (KDF)"""
    res = bytearray()
    iterations = (out_len + 31) // 32
    key_bits = struct.pack(">I", out_len * 8)

    for i in range(1, iterations + 1):
        i_buf = struct.pack(">I", i)
        data = i_buf + label + key_bits
        digest = hmac.new(key, data, hashlib.sha256).digest()
        res.extend(digest)

    return bytes(res[:out_len])


def derive_m2_keys(dh_secret: bytes, enrollee_nonce: bytes, enrollee_mac: bytes, registrar_nonce: bytes):
    """
    派生 M2 所需会话密钥:
    返回 (auth_key [32B], key_wrap_key [16B], emsk [32B])
    """
    # 1. DHKey = SHA-256(g^AB mod p)
    dh_key = hashlib.sha256(dh_secret).digest()

    # 2. KDK = HMAC-SHA-256(DHKey, N1 || EnrolleeMAC || N2)
    kdk_input = enrollee_nonce + enrollee_mac + registrar_nonce
    kdk = hmac.new(dh_key, kdk_input, hashlib.sha256).digest()

    # 3. 派生 80 字节密钥材料
    personalization = b"Wi-Fi Easy and Secure Key Derivation"
    derived = wps_kdf(kdk, personalization, 80)

    auth_key = derived[0:32]
    key_wrap_key = derived[32:48]
    emsk = derived[48:80]
    return auth_key, key_wrap_key, emsk


def encrypt_m2_settings(auth_key: bytes, key_wrap_key: bytes, plain_settings_tlv: bytes) -> bytes:
    """
    加密 M2 中的无线配置 TLV 数据:
    返回 Encrypted Settings TLV (0x1018) 的 Value 部分: IV (16B) + Ciphertext
    """
    # 1. 计算明文的 Key Wrap Authenticator (HMAC-SHA256 前 8 字节) 并追加到末尾
    key_wrap_auth = hmac.new(auth_key, plain_settings_tlv, hashlib.sha256).digest()[:8]
    data_to_pad = plain_settings_tlv + key_wrap_auth

    # 2. PKCS#7 填充 (128-bit / 16 字节块大小)
    padder = padding.PKCS7(128).padder()
    padded_data = padder.update(data_to_pad) + padder.finalize()

    # 3. 生成 16 字节随机 IV 并执行 AES-128-CBC 加密
    iv = os.urandom(16)
    cipher = Cipher(algorithms.AES(key_wrap_key), modes.CBC(iv))
    encryptor = cipher.encryptor()
    ciphertext = encryptor.update(padded_data) + encryptor.finalize()

    return iv + ciphertext


def compute_m2_authenticator(auth_key: bytes, m1_wsc_payload: bytes, m2_wsc_payload_without_auth: bytes) -> bytes:
    """
    计算 M2 报文的 Authenticator TLV (0x1005) 值 (8 字节)
    注意: 传入的必须是去掉外层 IEEE 1905.1 CMDU/TLV 头部的纯 WSC 帧数据
    """
    mac = hmac.new(auth_key, m1_wsc_payload + m2_wsc_payload_without_auth, hashlib.sha256).digest()
    return mac[:8]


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
        max_size = self.__slice_size - 14 - 8 - 3

        cur_size = 0
        tmp_list = []
        groups = []
        # IEEE1905.1分片不能任意分片,一个完整的TLV不能分开
        for tlv in self.__list:
            tlv_length = len(tlv)
            if tlv_length > max_size:
                raise ieee1905_1_error("tlv too big")
            t_length = cur_size + len(tlv)
            if t_length <= max_size:
                tmp_list.append(tlv)
            else:
                cur_size = 0
                groups.append(tmp_list)
                tmp_list = []
            ''''''
        if tmp_list:
            groups.append(tmp_list)

        frag_id = 0
        group_len = len(groups)
        for g in groups:
            flags = 0
            if relay:
                flags = 0b_0100_0000
            if group_len == frag_id + 1:
                flags |= 0b_1000_0000
            header = struct.pack("!BBHHBB", MSG_VERSION, 0, msg_type, msg_id, frag_id, flags)
            data = dst + src + struct.pack("!H", 0x893a) + header + b"".join(g) + bytes([0x00, 0x00, 0x00])
            results.append(data)
            frag_id += 1

        return results

    def build2(self, dst: str, src: str, msg_type: int, msg_id: int, relay: bool):
        byte_src = netutils.str_hwaddr_to_bytes(src)
        byte_dst = netutils.str_hwaddr_to_bytes(dst)

        return self.build(byte_dst, byte_src, msg_type, msg_id, relay)


class parser(ieee1905_1):
    __packets = None
    __frag_timeout = None
    __complete_packets = None

    def __init__(self):
        self.__packets = {}
        self.__complete_packets = []
        self.__frag_timeout = 3

    def set_frag_timeout(self, seconds: int):
        """设置分片超时
        """
        if seconds <= 0 or seconds > 30:
            raise ieee1905_1_error("time value error,value is 1 to 30")
        self.__frag_timeout = seconds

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
        if len(byte_data) < 25: return None
        dst_byte, src_byte, ether_type = struct.unpack("!6s6sH", byte_data[0:14])
        byte_data = byte_data[14:]
        ver, _, _type, msg_id, frag_id, flags, = struct.unpack("!BBHHBB", byte_data[0:8])
        byte_data = byte_data[8:]
        if ver != 0: return None

        k = dst_byte + src_byte + struct.pack("!HH", _type, msg_id)
        if k not in self.__packets:
            self.__packets[k] = {"time": time.time(), "is_ok": False, "frags": [], "src": src_byte, "dst": dst_byte,
                                 "last_flags": False}
        dic = self.__packets[k]
        tlv = self.__parse_tlv_format(byte_data)
        frags = dic['frags']
        frags.append(tlv)

        # 如果存在最后一个分片,那么设置已收到最后一个分片
        if flags & 0b_1000_0000 == 0b_1000_0000:
            dic['last_flags'] = True

        # 如果收到最后一个分片,那么检查其他分片是否都已经收到
        if dic['last_flags']:
            if frag_id + 1 != len(frags): return None

        tlvs = []
        for frag in frags:
            tlvs += frag
        del self.__packets[k]
        return dst_byte, src_byte, _type, msg_id, tlvs

    def get_tlv_value(self, _type, tlvs: list):
        r = None
        for _t, v in tlvs:
            if _t == _type:
                r = v
                break
            ''''''
        return r

    def parse_wsc_tlv(self, wsc: bytes):
        """解析WSC TLV的值
        """
        results = []
        while True:
            if len(wsc) == 0: break
            if len(wsc) < 4: raise ieee1905_1_error("wrong wsc format")
            data_type, length = struct.unpack("!HH", wsc[0:4])
            wsc = wsc[4:]
            data = wsc[0:length]
            if len(data) != length: raise ieee1905_1_error("wrong wsc data type length")
            wsc = wsc[length:]
            results.append((data_type, data,))
        return results

    def parse_ap_radio_basic_capabilities_tlv(self, value: bytes):
        if len(value) < 8:
            raise ieee1905_1_error("wrong ap radio basic capabilities format")
        ap_radio, max_bss, op_class_cnt = struct.unpack("!6sBB", value[0:8])
        ap_radio_id = int.from_bytes(ap_radio, byteorder="big")
        value = value[8:]
        op_list = []
        if len(value) != op_class_cnt * 3:
            raise ieee1905_1_error("wrong ap radio basic capabilities format")
        for i in range(op_class_cnt):
            a = i * 3
            b = i * 3 + 1
            c = i * 3 + 2
            op_class = value[a]
            max_transmit_power = value[b]
            non_op_channels = value[c]
            op_list.append(
                {"op_class": op_class, "max_transmit_power": max_transmit_power, "non_op_channels": non_op_channels, }
            )
        return ap_radio_id, max_bss, op_list

    def clear(self):
        now = time.time()
        dels = []
        for k in self.__packets:
            t = self.__packets[k]['time']
            if now - t > self.__frag_timeout: dels.append(k)
        for k in dels: del self.__packets[k]


class easymesh(object):
    # 发送回调函数
    __sent_cb_fn = None
    __parser = None
    # 控制器mac地址
    __controller_mac = None

    def __init__(self, controller_mac: str, sent_cb_fn):
        self.__sent_cb_fn = sent_cb_fn
        self.__parser = parser()
        self.__builder = builder()
        self.__controller_mac = netutils.str_hwaddr_to_bytes(controller_mac)

    def handle(self, eth_packet: bytes):
        if len(eth_packet) < 25: return
        r = self.__parser.parse(eth_packet)
        if r is None: return

        dst_byte, src_byte, _type, msg_id, tlvs = r
        # ap search request
        if _type == 0x0007:
            self.__handle_ap_search_req(src_byte, msg_id, tlvs)
        # handle WSC
        elif _type == 0x0009:
            self.__handle_m1(src_byte, msg_id, tlvs)
        else:
            pass

    def __send_ap_search_resp(self, al_mac: bytes, msg_id: int):
        b = builder()
        b.add_multi_tlv(
            [
                # AL MAC
                (0x01, self.__controller_mac),
                # supportedRole
                (15, bytes([0x00])),
                # SupportedFreqBand
                (16, bytes([0x00])),
                # Supported service information
                (0x80, bytes([0x01, 0x00]))
            ]
        )
        sents = b.build(al_mac, self.__controller_mac, MSG_TYPE_AP_AUTOCONF_RESP, msg_id, False)
        for sent in sents: self.__sent_cb_fn(sent)

    def __send_m2(self):
        pass

    def __handle_ap_search_req(self, src: bytes, msg_id: int, tlvs):
        al_mac = self.__parser.get_tlv_value(TLV_TYPE_AL_MAC, tlvs)
        if al_mac is None:
            logging.print_alert("the AP %s not have AL_MAC TLV" % netutils.byte_hwaddr_to_str(src))
            return
        search_role = self.__parser.get_tlv_value(0x0d, tlvs)
        if search_role is None:
            logging.print_alert("the AP %s not have SearchedRole TLV" % netutils.byte_hwaddr_to_str(src))
            return
        autoconfig_freq_band = self.__parser.get_tlv_value(0x0e, tlvs)
        if autoconfig_freq_band is None:
            logging.print_alert("the AP %s not have AutoconfigFreqBand TLV" % netutils.byte_hwaddr_to_str(src))
            return
        supported_service_information = self.__parser.get_tlv_value(0x80, tlvs)
        searched_service_information = self.__parser.get_tlv_value(0x81, tlvs)
        vendor_spec = self.__parser.get_tlv_value(0x0b, tlvs)

        self.__send_ap_search_resp(al_mac, msg_id)

    def __handle_m1(self, src: bytes, msg_id: int, tlvs):
        wsc = self.__parser.get_tlv_value(0x11, tlvs)
        if wsc is None:
            logging.print_alert("the AP %s not have WSC TLV" % netutils.byte_hwaddr_to_str(src))
            return
        ap_radio_basic_capabilities = self.__parser.get_tlv_value(0x85, tlvs)
        if ap_radio_basic_capabilities is None:
            logging.print_alert("the AP %s not have AP radio basic capabilities TLV" % netutils.byte_hwaddr_to_str(src))
            return
        wsc_attrs = self.__parser.parse_wsc_tlv(wsc)
        ap_radio_id, max_bss, op_list = self.__parser.parse_ap_radio_basic_capabilities_tlv(ap_radio_basic_capabilities)

    def loop(self):
        self.__parser.clear()


import socket

sock = socket.socket(
    socket.AF_PACKET,
    socket.SOCK_RAW,
    socket.htons(0x893A)
)
sock.bind(("enp0s4", 0))
cls = easymesh("6c:3c:8c:7c:b6:38", sock.send)
while True:
    packet, addr = sock.recvfrom(65535)
    cls.handle(packet)
    cls.loop()
