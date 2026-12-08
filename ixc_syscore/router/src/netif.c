#ifdef IXC_NETMAP
#define NETMAP_WITH_LIBS
#include <net/netmap_user.h>
#include <sys/ioctl.h>
#include<fcntl.h>
#endif

#include<stdio.h>
#include<stdlib.h>
#include<errno.h>
#include<string.h>
#include<unistd.h>
#include <sys/socket.h>
#include <netinet/ether.h>
#include <arpa/inet.h>

#include "netif.h"
#include "router.h"
#include "ether.h"
#include "addr_map.h"
#include "route.h"
#include "ip6.h"
#include "debug.h"
#include "npfwd.h"
#include "passthrough.h"

#include "../../../pywind/clib/ev/ev.h"
#include "../../../pywind/clib/netif/tuntap.h"
#include "../../../pywind/clib/netif/hwinfo.h"
#include "../../../pywind/clib/netutils.h"

static struct ixc_netif netif_objs[IXC_NETIF_MAX];
static struct ev_set *netif_ev_set;
static int netif_is_initialized=0;
// 接口是否已经被创建
static int netif_is_created=0;
// WAN是否是netmap模式
static int netif_wan_netmap_mode=0;

#ifdef IXC_NETMAP
struct nm_desc *netif_wan_nm_desc=NULL;
#endif

static int ixc_netif_readable_fn(struct ev *ev)
{
    struct ixc_netif *netif=ev->data;

    ixc_netif_rx_data(netif);

    return 0;
}

static int ixc_netif_writable_fn(struct ev *ev)
{
    struct ixc_netif *netif=ev->data;

    ixc_netif_tx_data(netif);

    return 0;
}

static int ixc_netif_timeout_fn(struct ev *ev)
{
    return 0;
}

static void ixc_netif_calc_speed(struct ixc_netif *netif)
{
    unsigned long long old_sec;
    unsigned long long n_sec;
    unsigned long long v,speed;

    // 获取现在的时间
    n_sec=time(NULL);

    old_sec=netif->sec_time;

    v= n_sec-old_sec;

    // 小于5s不采集
    if(v < 5) return;

    speed= (netif->rx_traffic-netif->rx_traffic_old)/v;
    netif->rx_traffic_speed=speed;

    speed=(netif->tx_traffic-netif->tx_traffic_old)/v;
    netif->tx_traffic_speed=speed;
    
    speed=(netif->rx_npkt_cnt-netif->rx_npkt_cnt_old)/v;
    netif->rx_npkt_speed=speed;

    speed=(netif->tx_npkt_cnt-netif->tx_npkt_cnt_old)/v;
    netif->tx_npkt_speed=speed;

    netif->rx_traffic_old=netif->rx_traffic;
    netif->tx_traffic_old=netif->tx_traffic;

    netif->rx_npkt_cnt_old=netif->rx_npkt_cnt;
    netif->tx_npkt_cnt_old=netif->tx_npkt_cnt;

    netif->sec_time=n_sec;
}

int ixc_netif_init(struct ev_set *ev_set)
{
    netif_ev_set=ev_set;
    bzero(&netif_objs,sizeof(struct ixc_netif)*IXC_NETIF_MAX);

    netif_is_initialized=1;

    return 0;
}

void ixc_netif_uninit(void)
{
    if(!netif_is_initialized) return;

    for(int n=0;n<IXC_NETIF_MAX;n++){
        if(netif_objs[n].is_used){
            ixc_netif_delete(n);
        }
    }

    netif_is_initialized=0;
    netif_is_created=0;
}

#ifdef IXC_NETMAP
static int __ixc_netif_create_for_wan_netmap_mode(const char *ifname)
{
    char name[256];
    int flags,fd;

    sprintf(name,"netmap:%s",ifname);
    netif_wan_nm_desc=nm_open(name,NULL,0,0);

    if(NULL==netif_wan_nm_desc) return -1;

    fd=NETMAP_FD(netif_wan_nm_desc);
    flags=fcntl(fd,F_GETFL,0);
    fcntl(fd,F_SETFL,flags | O_NONBLOCK);
    
    return fd;
}
static void __ixc_netif_wan_netmap_close() {
    nm_close(netif_wan_nm_desc);
}
#else
// WAN接口的NETMAP模式
static int __ixc_netif_create_for_wan_netmap_mode(const char *ifname){return -1;}
static void __ixc_netif_wan_netmap_close() {}
#endif

int ixc_netif_wan_netmap_mode_enable(int enable)
{
    // 没有编译NETMAP支持那么始终为0
    if(!IXC_NETMAP_SUPPORT){
        netif_wan_netmap_mode=0;
        return 0;
    }
    netif_wan_netmap_mode=enable;

    return 0;
}

int ixc_netif_create(const char *devname,char res_devname[],int if_idx)
{
    struct ixc_netif *netif=NULL;
    struct ev *ev;
    int fd=-1,rs;

    if(if_idx<0 || if_idx>IXC_NETIF_MAX){
        STDERR("wrong if index value\r\n");
        return -1;
    }

    netif=&netif_objs[if_idx];

    if(!netif_is_initialized){
        STDERR("please initialize netif\r\n");
        return -1;
    }

    if(netif->is_used){
        STDERR("ERROR:tap device has been opened\r\n");
        return -1;
    }

    bzero(netif,sizeof(struct ixc_netif));

    strcpy(res_devname,devname);

    if(!netif_wan_netmap_mode || IXC_NETIF_WAN!=if_idx){
        fd=tapdev_create(res_devname);
        if(fd<0){
            STDERR("ERROR:cannot create tap device %s\r\n",res_devname);
            ixc_router_exit();
            return -1;
        }
        tapdev_up(res_devname);
        tapdev_set_nonblocking(fd);
    }else{
        fd=__ixc_netif_create_for_wan_netmap_mode(res_devname);
        if(fd<0){
            STDERR("ERROR:cannot create socket for WAN netmap %s\r\n",devname);
            ixc_router_exit();
            return -1;
        }
    }

    strcpy(netif->devname,res_devname);

    ev=ev_create(netif_ev_set,fd);

    if(NULL==ev){
        if(!netif_wan_netmap_mode){
            tapdev_close(fd,res_devname);
        }else{
            close(fd);
        }
        STDERR("cannot ev for netif %s\r\n",res_devname);
        return -1;
    }

    EV_INIT_SET(ev,ixc_netif_readable_fn,ixc_netif_writable_fn,ixc_netif_timeout_fn,NULL,netif);
	rs=ev_modify(netif_ev_set,ev,EV_READABLE,EV_CTL_ADD);

	if(rs<0){
        ixc_netif_delete(if_idx);
		STDERR("cannot add to readablefor fd %d\r\n",fd);
		return -1;
	}

    netif->is_used=1;
    netif->fd=fd;
    netif->type=if_idx;
    netif->mtu_v4=1500;
    netif->mtu_v6=1500;
    netif->rx_traffic=0;
    netif->tx_traffic=0;

    netif->v6_prefix_preferred_lifetime=0xffffffff;
    netif->v6_prefix_valid_lifetime=0xffffffff;

    bzero(netif->ipaddr,4);
    bzero(netif->ip6addr,16);

    netif->sec_time=time(NULL);
    netif->sent_buf_count=0;
    netif_is_created=1;

    return fd;
}

void ixc_netif_delete(int if_idx)
{
    struct ixc_netif *netif;
    struct ixc_mbuf *m,*t;

    if(if_idx<0 || if_idx>IXC_NETIF_MAX){
        STDERR("wrong if index value\r\n");
        return;
    }

    if(!netif_is_initialized){
        STDERR("please initialize netif\r\n");
        return;
    }

    netif=&netif_objs[if_idx];

    if(!netif->is_used) return;

    ev_delete(netif_ev_set,ev_get(netif_ev_set,netif->fd));

    if(!netif_wan_netmap_mode || IXC_NETIF_WAN!=netif->type){
        tapdev_close(netif->fd,netif->devname);
    }else{
        __ixc_netif_wan_netmap_close();
    }

    // 此处回收mbuf
    m=netif->sent_first;
    while(NULL!=m){
        t=m->next;
        ixc_mbuf_put(m);
        m=t;
    }
    netif->is_used=0;
}

int ixc_netif_set_ip(int if_idx,unsigned char *ipaddr,unsigned char prefix,int is_ipv6)
{
    unsigned char mask[16];
    struct ixc_netif *netif;
    unsigned char subnet[16];
    int rs=0;
    
    if(if_idx<0 || if_idx>=IXC_NETIF_MAX){
        STDERR("wrong if index value\r\n");
        return -1;
    }
    
    netif=&netif_objs[if_idx];

    if(!netif->is_used){
        STDERR("cannot set ip,it is not opened\r\n");
        return -1;
    }

    subnet_calc_with_prefix(ipaddr,prefix,is_ipv6,subnet);
    msk_calc(prefix,is_ipv6,mask);
    
    /*
    if(!is_ipv6){
        // 首先对原来的路由进行删除
        ixc_route_del(subnet,prefix,is_ipv6);
        rs=ixc_route_add(subnet,prefix,ipaddr,is_ipv6);

        if(rs<0){
            STDERR("cannot add route to system\r\n");
            return -1;
        }
    }*/
    // 首先对原来的路由进行删除
    ixc_route_del(subnet,prefix,is_ipv6);

    if(is_ipv6){
        memcpy(netif->ip6addr,ipaddr,16);
        memcpy(netif->ip6_mask,mask,16);
        subnet_calc_with_prefix(ipaddr,prefix,1,netif->ip6_subnet);
        netif->isset_ip6=1;
        netif->ip6_prefix=prefix;
    }else{
        memcpy(netif->ipaddr,ipaddr,4);
        memcpy(netif->ip_mask,mask,4);
        subnet_calc_with_prefix(ipaddr,prefix,0,netif->ip_subnet);
        netif->isset_ip=1;
        netif->ip_prefix=prefix;
    }

    rs=ixc_route_add(subnet,prefix,ipaddr,is_ipv6);

    if(rs<0){
        STDERR("cannot add route to system\r\n");
        return -1;
    }

    return 0;
}

int ixc_netif_set_hwaddr(int if_idx,unsigned char *hwaddr)
{
    struct ixc_netif *netif;

    if(if_idx<0 || if_idx>IXC_NETIF_MAX){
        STDERR("wrong if index value\r\n");
        return -1;
    }

    netif=&netif_objs[if_idx];

    if(!netif->is_used){
        STDERR("cannot set ip,it is not opened\r\n");
        return -1;
    }

    //DBG_FLAGS;
    memcpy(netif->hwaddr,hwaddr,6);

    // 此处生成IPv6 local link相关信息
    ixc_ip6_local_link_get(hwaddr,netif->ip6_local_link_addr);
    bzero(netif->ip6_local_link_subnet,16);
    memcpy(netif->ip6_local_link_subnet,netif->ip6_local_link_addr,8);
    msk_calc(64,1,netif->ip6_local_link_mask);

    return 0;
}

static void ixc_netif_clear_mbuf_for_sent(struct ixc_netif *netif)
{
    // 每次丢第一个数据包
    struct ixc_mbuf *m=netif->sent_first,*tmp;
    if(NULL==m) return;

    tmp=m->next;
    netif->sent_first=tmp;

    if(NULL==tmp) netif->sent_last=NULL;
    netif->sent_buf_count-=1;

    ixc_mbuf_put(m);
}

int ixc_netif_send(struct ixc_mbuf *m)
{
    struct ixc_netif *netif=m->netif;

    if(!netif_is_initialized){
        STDERR("please initialize netif\r\n");
        return -1;
    }

    if(NULL==netif){
        ixc_mbuf_put(m);
        STDERR("empty netif\r\n");
        return -1;
    }
    if(NULL==m) return -1;

    m->next=NULL;

    // 超过规定发送缓冲区,那么执行丢包
    if(netif->sent_buf_count >= IXC_NETIF_SENT_BUF_SIZE){
        ixc_router_syslog("because of cannot send data,start drop packet");
        ixc_netif_clear_mbuf_for_sent(netif);
    }

    if(NULL==netif->sent_first){
        netif->sent_first=m;
    }else{
        netif->sent_last->next=m;
    }

    netif->sent_last=m;
    netif->sent_buf_count+=1;

    // WAN的NETMAP模式不及时发包,堆积到一定数据量之后再发送数据包
    if(IXC_NETIF_WAN==netif->type && netif_wan_netmap_mode){
        if(netif->sent_buf_count>=IXC_NETIF_WRITE_NUM){
            ixc_netif_tx_data(netif);
        }
    }else{
        ixc_netif_tx_data(netif);
    }

    return 0;
}

#ifdef IXC_NETMAP
/// wan netmap网卡发送数据
static int __ixc_netif_wan_netmap_tx(struct ixc_netif *netif)
{
    struct ixc_mbuf *m=NULL;
    ssize_t wsize=0;
    int rs=0,count=0;

    while(1){
        m=netif->sent_first;
        if(NULL==m) {
            rs=IXC_NETIF_ST_NODATA;
            break;
        };

        wsize=nm_inject(netif_wan_nm_desc,m->data+m->begin,m->end-m->begin);
        if(0==wsize){
            rs=IXC_NETIF_ST_HAVEDATA;
            break;
        }


        netif->tx_traffic+=wsize;
        netif->tx_npkt_cnt+=1;

        netif->sent_first=m->next;
        netif->sent_buf_count-=1;
    

        if(NULL==netif->sent_first) netif->sent_last=NULL;
        count+=1;

        ixc_mbuf_put(m);
    }

    if(count > 0) ioctl(netif->fd,NIOCTXSYNC);

    return rs;
}
#else
static int __ixc_netif_wan_netmap_tx(struct ixc_netif *netif){return 0;}
#endif

static int __ixc_netif_tap_tx(struct ixc_netif *netif)
{
    struct ixc_mbuf *m;
    ssize_t wsize;
    int rs=0;

    while(1){
        m=netif->sent_first;
        if(NULL==m) {
            rs=IXC_NETIF_ST_NODATA;
            break;
        };
        wsize=write(netif->fd,m->data+m->begin,m->end-m->begin);
        //STDERR("%x:%x:%x:%x:%x:%x\r\n",m->src_hwaddr[0],m->src_hwaddr[1],m->src_hwaddr[2],m->src_hwaddr[3],m->src_hwaddr[4],m->src_hwaddr[5]);

        if(wsize<0){
            if(EAGAIN==errno){
                rs=0;
                break;
            }else{
                rs=-1;
                break;
            }
        }

        netif->tx_traffic+=wsize;
        netif->tx_npkt_cnt+=1;

        netif->sent_first=m->next;
        netif->sent_buf_count-=1;
    

        if(NULL==netif->sent_first) netif->sent_last=NULL;

        ixc_mbuf_put(m);
    }

    return rs;
}

int ixc_netif_tx_data(struct ixc_netif *netif)
{
    
    struct ev *ev=ev_get(netif_ev_set,netif->fd);
    int rs=0;

    if(!netif_is_initialized){
        STDERR("please initialize netif\r\n");
        return -1;
    }

    if(!netif_wan_netmap_mode || IXC_NETIF_WAN!=netif->type){
        rs=__ixc_netif_tap_tx(netif);
    }else{
        rs=__ixc_netif_wan_netmap_tx(netif);
    }

    if(rs<0){
        STDERR("ERROR:tx data ERROR from net device %s\r\n",netif->devname);
        return -1;
    }

    // 加入到写入事件
    if(rs>=0 && NULL!=netif->sent_first) {
        // NETMAP模式特殊处理
        if(IXC_NETIF_WAN==netif->type && netif_wan_netmap_mode){
            if(netif->sent_buf_count>=IXC_NETIF_WRITE_NUM){
                ev_modify(netif_ev_set,ev,EV_WRITABLE,EV_CTL_ADD);
            }
        }else{
            ev_modify(netif_ev_set,ev,EV_WRITABLE,EV_CTL_ADD);
        }
    }
    // 如果没有数据可写那么删除写事件
    if(NULL==netif->sent_first) ev_modify(netif_ev_set,ev,EV_WRITABLE,EV_CTL_DEL);

    ixc_netif_calc_speed(netif);

    return rs;
}

#ifdef IXC_NETMAP
static int __ixc_netif_wan_netmap_receive(struct ixc_netif *netif,struct ixc_mbuf **res)
{
    int rs=0;
    struct ixc_mbuf *m,*m_head=NULL,*m_tail=NULL;
    void *buf;
    struct nm_pkthdr h;
    //int count=0;

    for(int n=0;n<IXC_NETIF_READ_NUM;n++){
        m=ixc_mbuf_get();
        if(NULL==m){
            STDERR("ERROR:cannot get mbuf\r\n");
            break;
        }
        buf = nm_nextpkt(netif_wan_nm_desc, &h);
        if(NULL==buf){
            ixc_mbuf_put(m);
            break;
        }

        netif->rx_traffic+=h.len;
        netif->rx_npkt_cnt+=1;
        
        m->netif=netif;
        m->begin=IXC_MBUF_BEGIN;
        m->offset=m->begin;
        m->tail=m->offset+h.len;
        m->end=m->tail;
        m->next=NULL;

        memcpy(m->data+m->begin,buf,h.len);

        if(NULL==m_head){
            m_head=m;
            m_tail=m;
        }else{
            m_tail->next=m;
            m_tail=m;
        }
        //count+=1;
    }

    *res=m_head;
    // 同步IO
    //if(count > 0) ioctl(netif->fd,NIOCRXSYNC);

    return rs;
}

void ixc_netif_wan_force_netmap_recv(void)
{
    struct ixc_netif *netif=ixc_netif_get(IXC_NETIF_WAN);
    ioctl(netif->fd,NIOCRXSYNC);

    ixc_netif_rx_data(netif);
}

#else
static int __ixc_netif_wan_netmap_receive(struct ixc_netif *netif,struct ixc_mbuf **res){return 0;}
void ixc_netif_wan_force_netmap_recv(void){}
#endif

static int __ixc_netif_tap_receive(struct ixc_netif *netif,struct ixc_mbuf **res)
{
    struct ixc_mbuf *m,*m_head=NULL,*m_tail=NULL;
    ssize_t rsize;
    int rs=0;

    for(int n=0;n<IXC_NETIF_READ_NUM;n++){
        m=ixc_mbuf_get();
        if(NULL==m){
            rs=0;
            // 这里内存不足只报错,不返回错误
            STDERR("ERROR:cannot get mbuf\r\n");
            break;
        }

        m->netif=netif;
        m->next=NULL;

        rsize=read(netif->fd,m->data+IXC_MBUF_BEGIN,IXC_MBUF_END-IXC_MBUF_BEGIN);
        
        if(rsize<0){
            if(EAGAIN==errno){
                ixc_mbuf_put(m);
                rs=0;
                break;
            }else{
                ixc_mbuf_put(m);
                STDERR("ERROR:netif read error\r\n");
                rs=-1;
                break;
            }
        }

        netif->rx_traffic+=rsize;
        netif->rx_npkt_cnt+=1;

        m->begin=IXC_MBUF_BEGIN;
        m->offset=m->begin;
        m->tail=m->offset+rsize;
        m->end=m->tail;

        if(NULL==m_head){
            m_head=m;
            m_tail=m;
        }else{
            m_tail->next=m;
            m_tail=m;
        }
    }

    *res=m_head;
    return rs;
}

int ixc_netif_rx_data(struct ixc_netif *netif)
{
    struct ixc_mbuf *m=NULL,*m_res=NULL;
    int rs=0;
    
    if(!netif_is_initialized){
        STDERR("please initialize netif\r\n");
        return -1;
    }

    if(!netif_wan_netmap_mode || IXC_NETIF_WAN!=netif->type){
        rs=__ixc_netif_tap_receive(netif,&m_res);
    }else{
        rs=__ixc_netif_wan_netmap_receive(netif,&m_res);
    }

    // 此处处理错误
    if(rs<0){
        STDERR("ERROR:recevice data error from net device %s\r\n",netif->devname);
        return -1;
    }
    for(;;){
        m=m_res;
        if(NULL==m) break;
        if(IXC_NETIF_LAN==netif->type){
            m->from=IXC_MBUF_FROM_LAN;
        }else if(IXC_NETIF_WAN==netif->type){
            m->from=IXC_MBUF_FROM_WAN;
        }else if(IXC_NETIF_PASS==netif->type){
            m->from=IXC_MBUF_FROM_PASS;
        }else{
            m->from=-1;
        }
        // 注意这条语句要在ether_handle之前,因为进入协议处理之后可能会修改next指针导致内存错乱
        m_res=m->next;
        // next重置为NULL,避免有些代码认为next不为空执行错误的逻辑,或者忘记初始化next认为默认NULL导致问题
        m->next=NULL;
        
        ixc_ether_handle(m); 
    }

    ixc_netif_calc_speed(netif);
    
    return rs;
}

struct ixc_netif *ixc_netif_get(int if_idx)
{
    struct ixc_netif *netif;
    if(if_idx<0 || if_idx>IXC_NETIF_MAX) return NULL;

    netif=&netif_objs[if_idx];

    if(!netif->is_used) return NULL;

    return netif;
}

int ixc_netif_no_used_get(void)
{
    struct ixc_netif *netif;
    int rs=-1;

    for(int n=1;n<IXC_NETIF_MAX;n++){
        netif=&netif_objs[n];
        if(netif->is_used) continue;
        rs=n;
        break;
    }

    return rs;
}

int ixc_netif_is_used(int if_idx)
{
    struct ixc_netif *netif;

    if(if_idx<0 || if_idx>IXC_NETIF_MAX) return 0;
    netif=&netif_objs[if_idx];

    return netif->is_used;
}

int ixc_netif_is_subnet(struct ixc_netif *netif,unsigned char *ip,int is_ipv6,int is_ip6_local_link)
{
    unsigned char result[16];

    if(!is_ipv6){
        subnet_calc_with_msk(ip,netif->ip_mask,0,result);
        if(!memcmp(result,netif->ip_subnet,4)) return 1;
        return 0;
    }

    if(is_ip6_local_link){
        subnet_calc_with_msk(ip,netif->ip6_local_link_mask,1,result);
        if(!memcmp(result,netif->ip6_local_link_subnet,16)) return 1;
        return 0;
    }

    subnet_calc_with_msk(ip,netif->ip6_mask,1,result);
    if(!memcmp(result,netif->ip6_subnet,16)) return 1;

    return 0;
}

struct ixc_netif *ixc_netif_get_with_subnet_ip(unsigned char *ip,int is_ipv6)
{
    struct ixc_netif *rs=NULL,*netif=NULL;

    if(NULL==ip) return rs;

    for(int n=0;n<IXC_NETIF_MAX;n++){
        netif=&netif_objs[n];
        if(!netif->is_used) continue;
        if(!ixc_netif_is_subnet(netif,ip,is_ipv6,0)) continue;
        rs=netif;
        break;
    }

    return rs;
}

int ixc_netif_unset_ip(int if_idx,int is_ipv6)
{
    struct ixc_netif *netif=ixc_netif_get(if_idx);

    if(NULL==netif){
        STDERR("not found netif index %d\r\n",if_idx);
        return -1;
    }

    if(is_ipv6) netif->isset_ip6=0;
    else netif->isset_ip=0;

    return 0;
}

int ixc_netif_wan6_iface_id_set(unsigned char *subnet)
{
    struct ixc_netif *netif=ixc_netif_get(IXC_NETIF_WAN);
    unsigned char unspec_addr[]=IXC_IP6ADDR_UNSPEC;

    if(NULL==netif){
        STDERR("cannot get WAN netif\r\n");
        return -1;
    }

    ixc_ip6_addr_get(netif->hwaddr,subnet,netif->ip6addr);
    msk_calc(128,1,netif->ip6_mask);

    netif->isset_ip6=1;
    netif->ip6_prefix=128;

    // 如果地址为空,那么取消IPv6
    if(!memcmp(unspec_addr,subnet,16)){
        netif->isset_ip6=0;
        ixc_route_del(unspec_addr,0,1);
    }
    
    return 0;
}

/*
inline
int ixc_netif_wan_sendable(void)
{
    struct ixc_netif *netif=&netif_objs[IXC_NETIF_WAN];

     // 首先尝试清空数据
    // netmap模式积累一定缓冲区之后再发送
    if(netif_wan_netmap_mode){
        if(netif->sent_buf_count>=64) ixc_netif_tx_data(netif);
    }else{
        ixc_netif_tx_data(netif);
    }

    if(NULL==netif->sent_first) return 1;

    return 0;
}*/

unsigned int ixc_netif_wan_force_tx_for_netmap(void)
{
    struct ixc_netif *netif=&netif_objs[IXC_NETIF_WAN];
    
    // 非netmap模式始终返回0,因为tap模式是直接发送
    // 如果无法写入则会加入到写入事件,不像netmap需要累积一定数据包发送
    if(!netif_wan_netmap_mode) return 0;

    ixc_netif_tx_data(netif);

    return netif->sent_buf_count;

}

int ixc_netif_mtu_set(int if_type,unsigned short v,int is_ipv6)
{
    struct ixc_netif *netif=ixc_netif_get(if_type);
    if(NULL==netif) return -1;

    if(v>1500) return -1;
    if(is_ipv6 && v<1280) return -1;
    // 限制IPv4 MTU大小
    if(!is_ipv6 && v<576) return -1;
    
    if(is_ipv6) netif->mtu_v6=v;
    else netif->mtu_v4=v;

    return 0;
}

int ixc_netif_traffic_get(int if_type,unsigned long long *rx_traffic,unsigned long long *tx_traffic)
{
    struct ixc_netif *netif=ixc_netif_get(if_type);
    if(NULL==netif) return -1;

    *rx_traffic=netif->rx_traffic;
    *tx_traffic=netif->tx_traffic;

    return 0;
}

int ixc_netif_traffic_speed_get(int if_type,\
unsigned long long *rx_traffic_speed,unsigned long long *tx_traffic_speed,\
unsigned long long *rx_npkt_speed,unsigned long long *tx_npkt_speed\
)
{
    struct ixc_netif *netif=ixc_netif_get(if_type);
    if(NULL==netif) return -1;

    *rx_traffic_speed=netif->rx_traffic_speed;
    *tx_traffic_speed=netif->tx_traffic_speed;

    *rx_npkt_speed=netif->rx_npkt_speed;
    *tx_npkt_speed=netif->tx_npkt_speed;

    return 0;
}

int ixc_netif_vlan_set_pass(int enable)
{
    struct ixc_netif *netif=ixc_netif_get(IXC_NETIF_WAN);

    netif->vlan_pass_enable=enable;

    return 0;
}

int ixc_netif_vlan_pass_is_enabled(void)
{
    struct ixc_netif *netif=ixc_netif_get(IXC_NETIF_WAN);

    return netif->vlan_pass_enable;
}

int ixc_netif_vlan_set(int vlan_id)
{
    struct ixc_netif *netif=ixc_netif_get(IXC_NETIF_WAN);
    
    if(vlan_id<0 || vlan_id > 4094) return -1;

    // 修改网卡MTU值,需要考虑是否重复设置,让mtu持续减少的问题
    // 现代网卡对VLAN数据包不会丢包,不需要考虑mtu
    /*if(0!=vlan_id && 0==netif->vlan_id){
        // 减少MTU
        netif->mtu_v4-=4;
        netif->mtu_v6-=4;
    }
    if(0==vlan_id && 0!=netif->vlan_id){
        netif->mtu_v4+=4;
        netif->mtu_v6+=4;
    }*/

    netif->vlan_id=vlan_id;

    return 0;
}