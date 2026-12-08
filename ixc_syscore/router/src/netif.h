#ifndef IXC_NETIF_H
#define IXC_NETIF_H

#include "mbuf.h"

#include "../../../pywind/clib/ev/ev.h"

#define IXC_NETIF_READ_NUM 64
#define IXC_NETIF_WRITE_NUM 64
// WRITE_NUM一定要比sent_buf_size要小
#define IXC_NETIF_SENT_BUF_SIZE 512
#define IXC_NETIF_MAX 3

#define IXC_NETIF_LAN 0
#define IXC_NETIF_WAN 1
// 直通接口
#define IXC_NETIF_PASS 2

// 状态,定义值必须大于等于0
// 没有数据
#define IXC_NETIF_ST_NODATA 0
// 还有数据
#define IXC_NETIF_ST_HAVEDATA 1

#ifdef IXC_NETMAP
#define IXC_NETMAP_SUPPORT 1
#else
#define IXC_NETMAP_SUPPORT 0
#endif

struct ixc_netif{
    struct ixc_mbuf *sent_first;
    struct ixc_mbuf *sent_last;

    // 网卡流量统计
    unsigned long long rx_traffic_old;
    unsigned long long tx_traffic_old;

    unsigned long long rx_traffic;
    unsigned long long tx_traffic;

    //包计数
    unsigned long long rx_npkt_cnt_old;
    unsigned long long tx_npkt_cnt_old;
    unsigned long long rx_npkt_cnt;
    unsigned long long tx_npkt_cnt;
    // 时间
    // 秒
    unsigned long long sec_time;
    // 网络速度
    unsigned long long rx_traffic_speed;
    unsigned long long tx_traffic_speed;
    // 包速度
    unsigned long long rx_npkt_speed;
    unsigned long long tx_npkt_speed;

    char devname[512];
    //
    int is_used;
    int type;
    //
    int fd;
    // 写入标志
#define IXC_NETIF_WRITE_FAIL -1
#define IXC_NETIF_WRITE_OK 0
    unsigned int sent_buf_count;
    // 是否设置了IPv4
    int isset_ip;
    // 是否设置了IPv6
    int isset_ip6;
    
    // IPv4 MTU大小
    int mtu_v4;
    // IPv6 MTU大小
    int mtu_v6;

    // ipv6地址生命周期
    unsigned int v6_prefix_valid_lifetime;
    unsigned int v6_prefix_preferred_lifetime;

    unsigned char ipaddr[4];
    unsigned char ip_mask[4];
    unsigned char ip_subnet[4];
    int ip_prefix;


    unsigned char ip6addr[16];
    unsigned char ip6_mask[16];
    unsigned char ip6_subnet[16];

    // IPv6的本地链路地址
    unsigned char ip6_local_link_addr[16];
    unsigned char ip6_local_link_mask[16];
    unsigned char ip6_local_link_subnet[16];

    int ip6_prefix;
    unsigned char pad1[4];
    //
    unsigned char hwaddr[6];
    unsigned char pad2[2];
    // IPv6的默认路由器
    unsigned char ip6_default_router_hwaddr[6];
    unsigned char pad3[2];

    // 网口VLAN ID
    int vlan_id;
    // 是否开启VLAN直通
    int vlan_pass_enable;
};

int ixc_netif_init(struct ev_set *ev_set);
void ixc_netif_uninit(void);

/// 是否使用netmap模式
int ixc_netif_wan_netmap_mode_enable(int enable);
int ixc_netif_create(const char *devname,char res_devname[],int if_idx);
void ixc_netif_delete(int if_idx);
int ixc_netif_set_ip(int if_idx,unsigned char *ipaddr,unsigned char prefix,int is_ipv6);

/// 设置硬件地址
int ixc_netif_set_hwaddr(int if_idx,unsigned char *hwaddr);

int ixc_netif_send(struct ixc_mbuf *m);

/// 发送数据
int ixc_netif_tx_data(struct ixc_netif *netif);
/// 接收数据
int ixc_netif_rx_data(struct ixc_netif *netif);
/// 获取网卡索引值
struct ixc_netif *ixc_netif_get(int if_idx);
/// 获取空的WAN网卡索引
int ixc_netif_no_used_get(void);
/// 检查是否在使用
int ixc_netif_is_used(int if_idx);
/// 检查是否和当前网卡在同一个网段
// 如果指定is_ipv6不为空,那么后面的is_ip6_local_link参数将不会被忽略
int ixc_netif_is_subnet(struct ixc_netif *netif,unsigned char *ip,int is_ipv6,int is_ip6_local_link);
/// 获取同网段的netif
struct ixc_netif *ixc_netif_get_with_subnet_ip(unsigned char *ip,int is_ipv6);

///不要设置IP地址
int ixc_netif_unset_ip(int if_idx,int is_ipv6);

/// 设置ipv6接口ID
// 注意设置接口ID需要在设置hwaddr之后
int ixc_netif_wan6_iface_id_set(unsigned char *subnet);

/// WAN是否可以发送数据
// int ixc_netif_wan_sendable(void);
/// 强制发送数据,只针对netmap模式
// 函数返回剩余的包个数
unsigned int ixc_netif_wan_force_tx_for_netmap(void);
void ixc_netif_wan_force_netmap_recv(void);

/// 设置MTU的值
int ixc_netif_mtu_set(int if_type,unsigned short v,int is_ipv6);

/// 获取网卡流量
int ixc_netif_traffic_get(int if_type,unsigned long long *rx_traffic,unsigned long long *tx_traffic);
/// 获取网卡当前速度
int ixc_netif_traffic_speed_get(int if_type,\
unsigned long long *rx_traffic_speed,unsigned long long *tx_traffic_speed,\
unsigned long long *rx_npkt_speed,unsigned long long *tx_npkt_speed\
);

/// 是否开启VLAN直通,只支持WAN
int ixc_netif_vlan_set_pass(int enable);
int ixc_netif_vlan_pass_is_enabled(void);
int ixc_netif_vlan_set(int vlan_id);

#endif