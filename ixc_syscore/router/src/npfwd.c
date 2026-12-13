#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include<arpa/inet.h>
#include<unistd.h>
#include<string.h>
#include<errno.h>

#include "npfwd.h"
#include "router.h"
#include "ether.h"
#include "ip.h"
#include "pppoe.h"

#include "../../../pywind/clib/debug.h"
#include "../../../pywind/clib/ev/ev.h"

static struct ixc_npfwd npfwd;
static struct ixc_npfwd_info npfwd_info[IXC_NPFWD_INFO_MAX];

static struct ixc_mbuf *npfwd_mbuf_first=NULL;
static struct ixc_mbuf *npfwd_mbuf_last=NULL;
static int npfwd_is_initialized=0;

static void ixc_npfwd_send2if_for_pppoe(struct ixc_mbuf *m)
{
    struct ixc_netif *netif=m->netif;
    int ip_ver;
    unsigned char *x,n;
    // 当发给PPPoE的时候,去除14字节以太网头部
    m->begin=m->begin+14;
    m->offset=m->begin;

    x=m->data+m->begin;
    n=x[0];

    ip_ver=(n & 0xf0) >> 4;

    if(4!=ip_ver && 6!=ip_ver){
        ixc_mbuf_put(m);
        return;
    }
    
    if(4==ip_ver){
        m->link_proto=0x0800;
    }else{
        m->link_proto=0x86dd;
    }

    memcpy(m->src_hwaddr,netif->hwaddr,6);
    ixc_pppoe_send(m);
}

static void ixc_nfpwd_fwd2lan_for_ieee1905_1(struct ixc_mbuf *mbuf)
{
    struct ixc_netif *netif=ixc_netif_get(IXC_NETIF_LAN);
    mbuf->netif=netif;

    ixc_ether_send(mbuf,0);
}

static void ixc_npfwd_rx_data(int fd)
{
    struct ixc_mbuf *m;
    unsigned int recv_size;
    struct sockaddr *from;
    struct sockaddr_in *from_addr;
    struct ixc_npfwd_header *header;
    struct ixc_npfwd_info *info;
    struct ixc_netif *netif;

    struct mmsghdr pkts[IXC_NPFWD_READ_NUM];
    struct iovec iovecs[IXC_NPFWD_READ_NUM];
    struct sockaddr addrs[IXC_NPFWD_READ_NUM];
    struct ixc_mbuf *mbufs[IXC_NPFWD_READ_NUM];
    int real_num=0,received_num;

    memset(pkts,0,sizeof(pkts));

    for(int n=0;n<IXC_NPFWD_READ_NUM;n++){
        m=ixc_mbuf_get();

        if(NULL==m){
            STDERR("ERROR:cannot get mbuf\r\n");
            break;
        }

        iovecs[n].iov_base=m->data+IXC_MBUF_BEGIN;
        iovecs[n].iov_len=IXC_MBUF_END-IXC_MBUF_BEGIN;

        pkts[n].msg_hdr.msg_iov=&iovecs[n];
        pkts[n].msg_hdr.msg_iovlen=1;
        pkts[n].msg_hdr.msg_name=&addrs[n];
        pkts[n].msg_hdr.msg_namelen=sizeof(struct sockaddr);

        mbufs[n]=m;

        real_num+=1;
    }
    if(0==real_num) return;
    
    received_num=recvmmsg(fd,pkts,real_num,0,NULL);
    if(0==received_num){
        STDERR("ERROR:cannot receive data from npfwd\r\n");
    }

    if(received_num<0){
        // 如果没有数据包,这里设置为0,回收mbuf
        received_num=0;
        if(EAGAIN!=errno){
            STDERR("ERROR:cannot receive data from npfwd\r\n");
        }
    }

    for(int n=0;n<received_num;n++){
        /*
        m=ixc_mbuf_get();
        if(NULL==m){
            STDERR("cannot get mbuf\r\n");
            break;
        }

        recv_size=recvfrom(fd,m->data+IXC_MBUF_BEGIN,IXC_MBUF_END-IXC_MBUF_BEGIN,0,&from,&fromlen);

        if(recv_size<0){
            ixc_mbuf_put(m);
            break;
        }*/

        m=mbufs[n];
        m->next=NULL;
        
        recv_size=pkts[n].msg_len;

        //DBG_FLAGS;
        // 检查是否满足最小长度要求
        if(sizeof(struct ixc_npfwd_header)>recv_size){
            ixc_mbuf_put(m);
            continue;
        }

        //DBG_FLAGS;
        m->begin=IXC_MBUF_BEGIN;
        m->offset=IXC_MBUF_BEGIN;
        m->tail=IXC_MBUF_BEGIN+recv_size;
        m->end=m->tail;

        header=(struct ixc_npfwd_header *)(m->data+m->offset);
        if(header->flags>=IXC_NPFWD_INFO_MAX){
            ixc_mbuf_put(m);
            continue;
        }

        //DBG_FLAGS;
        info=&(npfwd_info[header->flags]);

        // 如果未使用那么直接丢弃数据包
        if(!info->is_used){
            ixc_mbuf_put(m);
            continue;
        }

        // 验证地址来源,发送的地址必须和接收的地址一致
        from=&addrs[n];
        from_addr=(struct sockaddr_in *)(from);
        if(memcmp(&(from_addr->sin_addr.s_addr),info->address,4)){
            ixc_mbuf_put(m);
            continue;
        }
        // 验证端口是否合法
        if(from_addr->sin_port!=info->port){
            ixc_mbuf_put(m);
            continue;
        }

        //DBG_FLAGS;
        // 验证key是否一致
        if(memcmp(header->key,info->key,16)){
            ixc_mbuf_put(m);
            continue;
        }

        //DBG_FLAGS;
        // 找不到网卡直接丢弃数据包
        netif=ixc_netif_get(header->if_type);
        if(NULL==netif){
            ixc_mbuf_put(m);
            continue;
        }

        //DBG_FLAGS;
        m->begin=m->offset=m->begin+20;
        m->netif=netif;

        switch(header->flags){
            case IXC_FLAG_ARP:
            case IXC_FLAG_DHCP_CLIENT:
            case IXC_FLAG_DHCP_SERVER:
                // 如果是WAN口并开启了PPPoE,那么使用PPPoE封装
                if(IXC_NETIF_WAN==netif->type && ixc_pppoe_is_enabled() && IXC_FLAG_DHCP_CLIENT==header->flags){
                    ixc_npfwd_send2if_for_pppoe(m);
                }else{
                    ixc_ether_send2(m);
                }
                break;
            case IXC_FLAG_ROUTE_FWD:
                //DBG_FLAGS;
                ixc_ip_send(m);
                break;
            case IXC_FLAG_IEEE1905_1:
                ixc_nfpwd_fwd2lan_for_ieee1905_1(m);
                break;
            default:
                //DBG_FLAGS;
                ixc_mbuf_put(m);
                break;
        }
    }

    // 回收未填充数据的mbuf
    for(int n=received_num;n<real_num;n++){
        m=mbufs[n];
        ixc_mbuf_put(m);
    }
}

static void ixc_npfwd_tx_data(void)
{
    struct ixc_mbuf *m=npfwd_mbuf_first,*t;
    struct ixc_npfwd_header *header;
    struct ixc_npfwd_info *info;
    struct sockaddr_in sent_addr;
    struct ev *ev;
    ssize_t sent_size;
    socklen_t tolen;

    // 常量提前赋值,加快速度
    sent_addr.sin_family=AF_INET;
    tolen=sizeof(struct sockaddr_in);

    while(1){
        if(NULL==m) break;

        header=(struct ixc_npfwd_header *)(m->data+m->begin);
        info=&(npfwd_info[header->flags]);
        
        //DBG("%d\r\n",header->flags);
        // 如果转发已经关闭那么丢弃数据包
        if(!info->is_used){
            t=m->next;
            ixc_mbuf_put(m);
            m=t;
            continue;
        }

        //DBG_FLAGS;
        // 检查key是否已经发生变更,发生变更那么丢弃数据包
        if(memcmp(info->key,header->key,16)){
            t=m->next;
            ixc_mbuf_put(m);
            m=t;
            continue;
        }

        memcpy(&(sent_addr.sin_addr.s_addr),info->address,4);
        sent_addr.sin_port=info->port;

        // 这里不使用sendmmsg,因为数据会先被尝试发送,基本不可能堆积多个数据包还未被发送
        // 使用sendmmsg还需要增加封装的开销,同时也为了及时性不使用sendmmsg
        sent_size=sendto(npfwd.fileno,m->data+m->begin,m->end-m->begin,0,(struct sockaddr *)&sent_addr,tolen);
        if(sent_size<0){
            if(EAGAIN==errno){
                npfwd_mbuf_first=m;
            }else{
                // 此处避免发生错误堆积过多数据包导致内存被使用完毕
                t=m->next;
                ixc_mbuf_put(m);
                m=t;
                STDERR("error for send forward data\r\n");
            }
            break;
        }

        t=m->next;
        ixc_mbuf_put(m);
        m=t;
    }

    npfwd_mbuf_first=m;
    ev=ev_get(npfwd.ev_set,npfwd.fileno);

    if(NULL==npfwd_mbuf_first){
        npfwd_mbuf_last=NULL;
        ev_modify(npfwd.ev_set,ev,EV_WRITABLE,EV_CTL_DEL);
    }else{
        ev_modify(npfwd.ev_set,ev,EV_WRITABLE,EV_CTL_ADD);
    }
}

static int ixc_npfwd_readable_fn(struct ev *ev)
{
    ixc_npfwd_rx_data(ev->fileno);

    return 0;
}

static int ixc_npfwd_writable_fn(struct ev *ev)
{
    ixc_npfwd_tx_data();

    return 0;
}

static int ixc_npfwd_timeout_fn(struct ev *ev)
{
    return 0;
}

static int ixc_npfwd_del_fn(struct ev *ev)
{
    close(ev->fileno);
    return 0;
}

int ixc_npfwd_init(struct ev_set *ev_set)
{
    int listenfd,rs;
    struct sockaddr_in in_addr;
    char buf[256];
    struct ev *ev;

    bzero(npfwd_info,sizeof(struct ixc_npfwd_info)*IXC_NPFWD_INFO_MAX);

    listenfd=socket(AF_INET,SOCK_DGRAM,0);

    if(listenfd<0){
        STDERR("cannot create socket fileno\r\n");
        return -1;
    }

    memset(&in_addr,'0',sizeof(struct sockaddr_in));

    in_addr.sin_family=AF_INET;
    inet_pton(AF_INET,"127.0.0.1",buf);

    memcpy(&(in_addr.sin_addr.s_addr),buf,4);
	in_addr.sin_port=htons(8964);

    rs=bind(listenfd,(struct sockaddr *)&in_addr,sizeof(struct sockaddr));

    if(rs<0){
        STDERR("cannot bind npfwd\r\n");
        close(listenfd);

        return -1;
    }

    rs=ev_setnonblocking(listenfd);
	if(rs<0){
		close(listenfd);
		STDERR("cannot set nonblocking\r\n");
		return -1;
	}

    npfwd.fileno=listenfd;
    npfwd.ev_set=ev_set;

    ev=ev_create(ev_set,listenfd);
    if(NULL==ev){
		close(listenfd);
		STDERR("cannot create event for fd %d\r\n",listenfd);
		return -1;
	}

    if(ev_timeout_set(ev_set,ev,10)<0){
        ev_delete(ev_set,ev);
        close(listenfd);
		STDERR("cannot set timeout for fd %d\r\n",listenfd);
        return -1;
	}

	EV_INIT_SET(ev,ixc_npfwd_readable_fn,ixc_npfwd_writable_fn,ixc_npfwd_timeout_fn,ixc_npfwd_del_fn,&npfwd);
	rs=ev_modify(ev_set,ev,EV_READABLE,EV_CTL_ADD);

	if(rs<0){
		ev_delete(ev_set,ev);
		STDERR("cannot add to readable for fd %d\r\n",listenfd);
		return -1;
	}

    npfwd_is_initialized=1;
    npfwd.ev=ev;

    return 0;
}

void ixc_npfwd_uninit(void)
{
    if(!npfwd_is_initialized) return;

    ev_delete(npfwd.ev_set,npfwd.ev);
    npfwd_is_initialized=0;
}

int ixc_npfwd_send_raw(struct ixc_mbuf *m,unsigned char ipproto,unsigned char flags)
{
    struct ixc_npfwd_info *info;
    struct ixc_npfwd_header *header;

    if(NULL==m) return -1;
    // 检查索引是否合法
    if(flags>=IXC_NPFWD_INFO_MAX){
        ixc_mbuf_put(m);
        return -2;
    }

    info=&(npfwd_info[flags]);

    if(!info->is_used){
        ixc_mbuf_put(m);
        return -3;
    }

    m->next=NULL;

    m->begin=m->begin-20;
    m->offset=m->begin;

    header=(struct ixc_npfwd_header *)(m->data+m->begin);
    
    // 复制key
    memcpy(header->key,info->key,16);

    if(NULL!=m->netif) header->if_type=m->netif->type;
    else header->if_type=0;
    
    header->ipproto=ipproto;
    header->flags=flags;

    if(NULL==npfwd_mbuf_first){
        npfwd_mbuf_first=m;
    }else{
        npfwd_mbuf_last->next=m;
    }
    npfwd_mbuf_last=m;

    // 立即发送数据
    ixc_npfwd_tx_data();

    return 0;
}

int ixc_npfwd_set_forward(unsigned char *key,unsigned char *v4addr,unsigned short port,int flags)
{
    struct ixc_npfwd_info *info;

    if(port<1 || port>0xfffe){
        STDERR("wrong port number\r\n");
        return -1;
    }

    if(flags>=IXC_NPFWD_INFO_MAX){
        STDERR("wrong flags value\r\n");
        return -2;
    }

    //DBG("%d\r\n",flags);
    info=&(npfwd_info[flags]);

    memcpy(info->key,key,16);
    // 直接转换为网络序,避免发送再多转换一次
    info->port=htons(port);
    info->is_used=1;
    
    memcpy(info->address,v4addr,4);

    return 0;
}

void ixc_npfwd_disable(int flags)
{
    struct ixc_npfwd_info *info;
    if(flags>=IXC_NPFWD_INFO_MAX) return;

    info=&(npfwd_info[flags]);
    info->is_used=0;
}