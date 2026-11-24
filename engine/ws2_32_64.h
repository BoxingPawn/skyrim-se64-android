/* WS2_32 Win64 offline profile: "machine with no network connectivity".
 * Full64 opaque SOCKET/WSAEVENT registry tokens, never host fds; every
 * DWORD/WORD/int argument narrowed explicitly. WSAStartup fills WSADATA in
 * the x64 field order (the two deprecated u_shorts move in front of
 * lpVendorInfo and the string arrays, unlike x86; size 408). No remote
 * operation ever succeeds: connect -> WSAENETUNREACH, name resolution ->
 * WSAHOST_NOT_FOUND/EAI_NONAME, bind/listen accept loopback/ANY only and
 * accept/recv/select see no peers. select/WSAWaitForMultipleEvents honor a
 * finite timeout exactly (host nanosleep, never longer) and never fake a
 * ready event; infinite/NULL waits and window-message routing
 * (WSAAsyncSelect) are explicit SE_TARGET stops. WSAGetLastError is the
 * per-thread Win32 slot (se_win_error; one SeCpu per guest thread), which
 * equals GetLastError on modern Windows. Stops leave guest state intact.
 *
 * Offline name resolution: gethostname reports the declared host name
 * ("SE64"); gethostbyname/GetAddrInfoW resolve exactly that name and
 * "localhost" (case-insensitive) to a single AF_INET 127.0.0.1 entry built
 * in a caller-provided static scratch region (single live hostent and one
 * addrinfoW coexist at fixed offsets, like the per-call Winsock storage);
 * every other name fails with WSAHOST_NOT_FOUND 11001 (gethostbyname sets
 * WSAGetLastError; GetAddrInfoW returns EAI_NONAME=11001 directly, matching
 * ws2tcpip.h). FreeAddrInfoW accepts only the pointer we handed out.
 */
#ifndef SE64_WS2_32_64_H
#define SE64_WS2_32_64_H
#include "abi.h"
#include "win64.h"
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
enum{SE_WS2_MAX_SOCKETS=32,SE_WS2_MAX_EVENTS=32,SE_WS2_FDS=64,
     SE_WS2_WSADESCRIPTION_LEN=256,SE_WS2_WSASYS_STATUS_LEN=128,SE_WS2_WSADATA_SIZE=408,
     SE_WS2_SEC_CAP=3600};
/* Static name-resolution storage layout (caller-provided 256-byte region):
 * hostent x64 (32B) + canonical name, alias list, address list, 127.0.0.1,
 * then addrinfoW x64 (48B) + sockaddr_in + optional AI_CANONNAME wide name. */
enum{SE_WS2_N_HOSTENT=0,SE_WS2_N_HNAME=32,SE_WS2_N_HALIASES=64,SE_WS2_N_HADDRLIST=80,
     SE_WS2_N_HADDR=96,SE_WS2_N_AI=128,SE_WS2_N_AISOCK=192,SE_WS2_N_AICANON=208,SE_WS2_NAMES_SIZE=256};
#define SE_WS2_HOST_NAME "SE64" /* the declared host name reported by gethostname */
#define SE_WS2_INVALID UINT64_MAX /* INVALID_SOCKET/SOCKET_ERROR: full64 ~0, UINT_PTR on x64 */
#define SE_WS2_BASE UINT64_C(0x7a00000000)
#define SE_WS2_EVENT_BASE UINT64_C(0x7b00000000)
typedef struct{uint64_t token;uint16_t type,protocol;int bound,listening,nonblocking;uint32_t addr;uint16_t port;}SeWs2Socket;
typedef struct{uint64_t token;int active;}SeWs2Event;
typedef struct{pthread_mutex_t gate;SeWs2Socket sockets[SE_WS2_MAX_SOCKETS];SeWs2Event events[SE_WS2_MAX_EVENTS];
 unsigned socket_count,event_count,startup_refs;uint64_t sequence;uint64_t inet_scratch;unsigned inet_scratch_size;
 uint64_t names_scratch;unsigned names_scratch_size;}SeWs2;
static inline int se_ws2_setup(SeWs2*s,uint64_t inet_scratch,unsigned inet_scratch_size){
 if(!s||inet_scratch_size<32)return -1;memset(s,0,sizeof *s);
 s->inet_scratch=inet_scratch;s->inet_scratch_size=inet_scratch_size;return pthread_mutex_init(&s->gate,NULL);
}
/* Optional static hostent/addrinfoW storage; without it the resolvable names
 * are explicit SE_TARGET stops instead of resolved results. */
static inline int se_ws2_set_names(SeWs2*s,uint64_t names_scratch,unsigned names_scratch_size){
 if(!s||names_scratch_size<SE_WS2_NAMES_SIZE)return -1;
 s->names_scratch=names_scratch;s->names_scratch_size=names_scratch_size;return SE_OK;
}
static inline void se_ws2_destroy(SeWs2*s){pthread_mutex_destroy(&s->gate);memset(s,0,sizeof *s);}
/* Engine error -1 (c->error set) or a Winsock error code (0 = success). */
static inline int se_ws2_read_ascii(SeCpu*c,uint64_t address,unsigned limit,char*buffer,unsigned*length){
 for(unsigned i=0;i<limit;++i){uint8_t byte=(uint8_t)se_load(c,address+i,1);if(c->error)return -1;
  if(!(buffer[i]=(char)byte)){*length=i;return SE_OK;}}
 return 10022; /* unterminated past the declared bound: WSAEINVAL */
}
/* Read a UTF-16 guest string, up to 256 units, into a NUL-terminated buffer.
 * 0 ok, 10022 unterminated (never one of the declared names), -1 engine. */
static inline int se_ws2_read_wide(SeCpu*c,uint64_t address,uint16_t*buffer){
 for(unsigned i=0;i<256;++i){uint16_t unit=(uint16_t)se_load(c,address+(uint64_t)i*2,2);
  if(c->error)return -1;buffer[i]=unit;if(!unit)return SE_OK;}
 buffer[256]=0;return 10022;
}
/* Case-insensitive comparisons (DNS names): terminated text vs ASCII literal. */
static inline int se_ws2_ascii_matches(const char*text,const char*literal){
 for(unsigned i=0;;++i){unsigned a=(unsigned char)text[i],b=(unsigned char)literal[i];
  if(a>='A'&&a<='Z')a+=32;if(b>='A'&&b<='Z')b+=32;if(a!=b)return 0;if(!b)return 1;}
}
static inline int se_ws2_wide_matches(const uint16_t*units,const char*literal){
 for(unsigned i=0;;++i){unsigned a=units[i],b=(unsigned char)literal[i];
  if(a>='A'&&a<='Z')a+=32;if(b>='A'&&b<='Z')b+=32;if(a!=b)return 0;if(!b)return 1;}
}
static inline int se_ws2_sockaddr_in(SeCpu*c,uint64_t address,uint64_t namelen,uint16_t*family,uint32_t*addr,uint16_t*port){
 if(namelen<16)return 10014; /* WSAEFAULT: smaller than sockaddr_in */
 *family=(uint16_t)se_load(c,address,2);*port=(uint16_t)se_load(c,address+2,2);*addr=(uint32_t)se_load(c,address+4,4);
 return c->error?-1:SE_OK;
}
static inline void se_ws2_word(SeCpu*c,uint64_t address,const char*text){ /* zero-filled fixed slot */
 unsigned i=0;for(;text[i];++i)se_store(c,address+i,(uint8_t)text[i],1);se_store(c,address+i,0,1);
}
static inline int se_ws2_fail(SeCpu*c,uint32_t error){se_win_error(c,error);return se_crt_return(c,SE_WS2_INVALID);}
static inline int se_ws2_ok(SeCpu*c,int64_t value){return se_crt_return(c,(uint64_t)value);}
static inline int se_ws2_find_socket(SeWs2*s,uint64_t token){for(unsigned i=0;i<s->socket_count;++i)if(s->sockets[i].token==token)return(int)i;return -1;}
static inline int se_ws2_find_event(SeWs2*s,uint64_t token){for(unsigned i=0;i<s->event_count;++i)if(s->events[i].active&&s->events[i].token==token)return(int)i;return -1;}
/* Host sleep honoring exactly the requested span, EINTR-safe, never longer. */
static inline int se_ws2_sleep(int64_t nanoseconds){
 struct timespec pause={nanoseconds/1000000000,nanoseconds%1000000000};
 while(nanosleep(&pause,&pause)&&errno==EINTR){}
 return SE_OK;
}
/* Negotiation per docs: support 1.0/1.1/2.0/2.1/2.2, request verbatim,
 * wHighVersion 2.2; anything higher (or an unknown minor) 10092. */
static inline int se_wsa_startup_import(SeCpu*c,SeWs2*s){
 uint16_t requested=(uint16_t)se_winarg(c,0);uint64_t data=se_winarg(c,1);if(c->error)return c->error;
 unsigned major=requested&0xff,minor=requested>>8;
 if(requested<0x0100||major>2||(major==1&&minor>1)||(major==2&&minor>2))return se_ws2_fail(c,10092);
 if(!se_ptr(c,data,SE_WS2_WSADATA_SIZE,1))return c->error;
 for(unsigned i=0;i<SE_WS2_WSADATA_SIZE;++i)se_store(c,data+i,0,1);
 se_store(c,data+0,requested,2);se_store(c,data+2,0x0202,2);
 /* iMaxSockets/iMaxUdpDg: retained for compatibility, no limit in Winsock 2. */
 se_store(c,data+4,0,2);se_store(c,data+6,0,2);
 se_ws2_word(c,data+16,"WinSock 2.0");se_ws2_word(c,data+273,"Running");
 if(c->error)return c->error;++s->startup_refs;return se_ws2_ok(c,0);
}
static inline int se_wsa_cleanup_import(SeCpu*c,SeWs2*s){
 if(!s->startup_refs)return se_ws2_fail(c,10093);/* WSANOTINITIALISED */
 --s->startup_refs;return se_ws2_ok(c,0);
}
static inline int se_wsa_get_last_error_import(SeCpu*c){return se_ws2_ok(c,(uint32_t)c->last_error);}
static inline int se_wsa_socket_import(SeCpu*c,SeWs2*s){
 uint64_t family=se_winarg(c,0),type=se_winarg(c,1),protocol=se_winarg(c,2);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(family!=2)return se_ws2_fail(c,10047); /* AF_INET only: WSAEAFNOSUPPORT */
 if(type!=1&&type!=2)return se_ws2_fail(c,10044);
 uint64_t allowed=type==1?6:17;
 if(protocol&&protocol!=allowed)return se_ws2_fail(c,10091); /* WSAEPROTONOSUPPORT */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 if(s->socket_count==SE_WS2_MAX_SOCKETS||s->sequence==UINT32_MAX){se_capacity_stop64(c,s->sequence==UINT32_MAX?"socket_tokens":"sockets",s->sequence==UINT32_MAX?s->sequence:s->socket_count,s->sequence==UINT32_MAX?UINT32_MAX:SE_WS2_MAX_SOCKETS,1);pthread_mutex_unlock(&s->gate);return c->error;}
 uint64_t token=SE_WS2_BASE+(++s->sequence);
 s->sockets[s->socket_count++]=(SeWs2Socket){token,(uint16_t)type,(uint16_t)protocol,0,0,0,0,0};pthread_mutex_unlock(&s->gate);
 return se_ws2_ok(c,token);
}
static inline int se_closesocket_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,10038);}
 s->sockets[index]=s->sockets[--s->socket_count];pthread_mutex_unlock(&s->gate);return se_ws2_ok(c,0);
}
static inline int se_connect_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),name=se_winarg(c,1),namelen=se_winarg(c,2);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 uint16_t family;uint32_t addr;uint16_t port;int failure=se_ws2_sockaddr_in(c,name,namelen,&family,&addr,&port);
 if(failure<0)return c->error;if(failure)return se_ws2_fail(c,(uint32_t)failure);
 if(family!=2)return se_ws2_fail(c,10047);
 return se_ws2_fail(c,10051); /* offline machine: no route, WSAENETUNREACH */
}
static inline int se_bind_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),name=se_winarg(c,1),namelen=se_winarg(c,2);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,10038);}
 if(s->sockets[index].bound){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,10022);}
 pthread_mutex_unlock(&s->gate);
 uint16_t family;uint32_t addr;uint16_t port;int failure=se_ws2_sockaddr_in(c,name,namelen,&family,&addr,&port);
 if(failure<0)return c->error;if(failure)return se_ws2_fail(c,(uint32_t)failure);
 if(family!=2)return se_ws2_fail(c,10047);
 int loopback=(addr&0xff)==127; /* sin_addr is in-memory bytes: first octet is the low byte */
 if(!loopback&&addr)return se_ws2_fail(c,10049); /* WSAEADDRNOTAVAIL: only loopback/ANY exist */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 for(unsigned i=0;i<s->socket_count;++i)if(i!=(unsigned)index&&s->sockets[i].bound&&s->sockets[i].port==port&&(s->sockets[i].addr==addr||!s->sockets[i].addr||!addr)){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,10048);}
 s->sockets[index].bound=1;s->sockets[index].addr=addr;s->sockets[index].port=port; /* port 0 kept: no ephemeral allocation is observable here */
 pthread_mutex_unlock(&s->gate);return se_ws2_ok(c,0);
}
static inline int se_listen_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0);uint64_t backlog=se_winarg(c,1);if(c->error)return c->error;(void)backlog;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,10038);}
 if(!s->sockets[index].bound){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,10022);}
 s->sockets[index].listening=1;pthread_mutex_unlock(&s->gate);return se_ws2_ok(c,0);
}
static inline int se_accept_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 int listening=index>=0&&s->sockets[index].listening;pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 if(!listening)return se_ws2_fail(c,10022);
 /* No peer ever connects; a blocking accept would pend forever on this
  * machine, which the oracle cannot do: WSAEWOULDBLOCK. */
 return se_ws2_fail(c,10035);
}
static inline int se_send_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 return se_ws2_fail(c,10057); /* nothing is ever connected: WSAENOTCONN */
}
static inline int se_recv_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),flags=se_winarg(c,3);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(flags&&flags!=2)return c->error=SE_TARGET; /* MSG_PEEK only; OOB unmodeled */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 int type=index>=0?s->sockets[index].type:0;pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 if(type==1)return se_ws2_fail(c,10057); /* stream: WSAENOTCONN */
 return se_ws2_fail(c,10035); /* datagram: nothing pending, would pend on a blocking socket */
}
static inline int se_shutdown_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),how=se_winarg(c,1);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(how>2)return se_ws2_fail(c,10022);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 int type=index>=0?s->sockets[index].type:0;pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 if(type!=1)return c->error=SE_TARGET; /* UDP shutdown semantics unverified: stop */
 return se_ws2_fail(c,10057); /* never connected */
}
static inline int se_gethostname_import(SeCpu*c,SeWs2*s){
 uint64_t name=se_winarg(c,0);int32_t namelen=(int32_t)(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(namelen<5)return se_ws2_fail(c,10014); /* "SE64" plus NUL; int arg narrowed */
 if(!se_ptr(c,name,5,1))return c->error;
 se_ws2_word(c,name,SE_WS2_HOST_NAME);return c->error?c->error:se_ws2_ok(c,0);
}
static inline int se_ws2_names_region(SeWs2*s,uint64_t*base){ /* 0 ok, -1 not provided: stop */
 if(!s->names_scratch||s->names_scratch_size<SE_WS2_NAMES_SIZE)return -1;
 *base=s->names_scratch;return SE_OK;
}
static inline int se_gethostbyname_import(SeCpu*c,SeWs2*s){
 uint64_t name=se_winarg(c,0);if(c->error)return c->error;
 if(!s->startup_refs){se_win_error(c,10093);return se_crt_return(c,0);} /* NULL hostent */
 if(!name){se_win_error(c,11001);return se_crt_return(c,0);} /* no name to resolve offline */
 char buffer[256];unsigned length;int failure=se_ws2_read_ascii(c,name,sizeof buffer,&buffer[0],&length);
 if(failure<0)return c->error;if(failure)return c->error=SE_TARGET;
 int loopback=se_ws2_ascii_matches(buffer,"localhost"),self=se_ws2_ascii_matches(buffer,SE_WS2_HOST_NAME);
 if(!loopback&&!self){se_win_error(c,11001);return se_crt_return(c,0);} /* WSAHOST_NOT_FOUND; WSAGetLastError set, NULL hostent */
 uint64_t base;if(se_ws2_names_region(s,&base)<0||!se_ptr(c,base,SE_WS2_NAMES_SIZE,1))return c->error=SE_TARGET;
 const char*canonical=loopback?"localhost":SE_WS2_HOST_NAME;
 se_ws2_word(c,base+SE_WS2_N_HNAME,canonical); /* lowercase canonical name, zero-filled slot */
 se_store(c,base+SE_WS2_N_HOSTENT+0,base+SE_WS2_N_HNAME,8); /* h_name */
 se_store(c,base+SE_WS2_N_HOSTENT+8,base+SE_WS2_N_HALIASES,8); /* h_aliases */
 se_store(c,base+SE_WS2_N_HOSTENT+16,2,2); /* h_addrtype = AF_INET */
 se_store(c,base+SE_WS2_N_HOSTENT+18,4,2); /* h_length */
 se_store(c,base+SE_WS2_N_HOSTENT+24,base+SE_WS2_N_HADDRLIST,8); /* h_addr_list */
 se_store(c,base+SE_WS2_N_HALIASES,0,8); /* empty alias list */
 se_store(c,base+SE_WS2_N_HADDRLIST+0,base+SE_WS2_N_HADDR,8); /* one address, then NULL */
 se_store(c,base+SE_WS2_N_HADDRLIST+8,0,8);
 se_store(c,base+SE_WS2_N_HADDR,0x0100007f,4); /* in-memory 127.0.0.1 bytes */
 return c->error?c->error:se_ws2_ok(c,base+SE_WS2_N_HOSTENT); /* per-call static storage */
}
static inline int se_get_addr_info_w_import(SeCpu*c,SeWs2*s){
 uint64_t node=se_winarg(c,0),service=se_winarg(c,1),hints=se_winarg(c,2),result=se_winarg(c,3);if(c->error)return c->error;
 if(!s->startup_refs){se_win_error(c,10093);return se_crt_return(c,10093);}
 if(!node)return c->error=SE_TARGET; /* NULL-node AI_PASSIVE/loopback path unmodeled: stop */
 if(!se_ptr(c,result,8,1))return c->error; /* success would write; verify before failing */
 uint16_t units[257];int failure=se_ws2_read_wide(c,node,units);if(failure<0)return c->error;
 uint32_t hflags=0,hfamily=0,hsocktype=0,hprotocol=0;
 if(hints){if(!se_ptr(c,hints,48,0))return c->error; /* addrinfoW x64 layout */
  hflags=(uint32_t)se_load(c,hints+0,4);hfamily=(uint32_t)se_load(c,hints+4,4);
  hsocktype=(uint32_t)se_load(c,hints+8,4);hprotocol=(uint32_t)se_load(c,hints+12,4);if(c->error)return c->error;}
 int loopback=se_ws2_wide_matches(units,"localhost"),self=se_ws2_wide_matches(units,SE_WS2_HOST_NAME);
 if(!loopback&&!self)return se_crt_return(c,11001); /* EAI_NONAME; the return code carries it */
 if(hfamily&&hfamily!=2)return se_crt_return(c,11001); /* AF_INET only offline: nothing in that family */
 if(service)return c->error=SE_TARGET; /* service/port resolution unmodeled: stop */
 uint64_t base;if(se_ws2_names_region(s,&base)<0||!se_ptr(c,base,SE_WS2_NAMES_SIZE,1))return c->error=SE_TARGET;
 const char*canonical=loopback?"localhost":SE_WS2_HOST_NAME;
 se_store(c,base+SE_WS2_N_AI+0,hflags,4); /* ai_flags inherited from hints */
 se_store(c,base+SE_WS2_N_AI+4,2,4); /* ai_family = AF_INET */
 se_store(c,base+SE_WS2_N_AI+8,hsocktype,4); /* ai_socktype inherited (0 without hints) */
 se_store(c,base+SE_WS2_N_AI+12,hprotocol,4); /* ai_protocol inherited */
 se_store(c,base+SE_WS2_N_AI+16,16,8); /* ai_addrlen = sizeof(sockaddr_in) */
 se_store(c,base+SE_WS2_N_AI+24,hflags&2?base+SE_WS2_N_AICANON:0,8); /* AI_CANONNAME */
 se_store(c,base+SE_WS2_N_AI+32,base+SE_WS2_N_AISOCK,8); /* ai_addr */
 se_store(c,base+SE_WS2_N_AI+40,0,8); /* ai_next: single entry */
 se_store(c,base+SE_WS2_N_AISOCK+0,2,2); /* sin_family */
 se_store(c,base+SE_WS2_N_AISOCK+2,0,2); /* sin_port */
 se_store(c,base+SE_WS2_N_AISOCK+4,0x0100007f,4); /* sin_addr = 127.0.0.1 in-memory bytes */
 for(unsigned i=0;i<8;++i)se_store(c,base+SE_WS2_N_AISOCK+8+i,0,1); /* sin_zero */
 if(hflags&2)for(unsigned i=0;canonical[i];++i)se_store(c,base+SE_WS2_N_AICANON+(uint64_t)i*2,(uint16_t)(unsigned char)canonical[i],2);
 if(hflags&2)se_store(c,base+SE_WS2_N_AICANON+(uint64_t)strlen(canonical)*2,0,2);
 se_store(c,result,base+SE_WS2_N_AI,8);
 return c->error?c->error:se_ws2_ok(c,0);
}
static inline int se_free_addr_info_w_import(SeCpu*c,SeWs2*s){ /* void import */
 uint64_t address=se_winarg(c,0);if(c->error)return c->error;
 if(address&&(!s->names_scratch||address!=s->names_scratch+SE_WS2_N_AI)){c->error=SE_TARGET;return c->error;} /* never allocated here */
 se_crt_return(c,0);return SE_OK;
}
static inline int se_htons_import(SeCpu*c){uint16_t value=(uint16_t)se_winarg(c,0);if(c->error)return c->error;return se_ws2_ok(c,(uint16_t)((value>>8)|(value<<8)));}
static inline int se_ntohs_import(SeCpu*c){uint16_t value=(uint16_t)se_winarg(c,0);if(c->error)return c->error;return se_ws2_ok(c,(uint16_t)((value>>8)|(value<<8)));}
static inline int se_htonl_import(SeCpu*c){uint32_t value=(uint32_t)se_winarg(c,0);if(c->error)return c->error;return se_ws2_ok(c,((value&0xff)<<24)|((value&0xff00)<<8)|((value>>8)&0xff00)|((value>>24)&0xff));}
static inline int se_ntohl_import(SeCpu*c){uint32_t value=(uint32_t)se_winarg(c,0);if(c->error)return c->error;return se_ws2_ok(c,((value&0xff)<<24)|((value&0xff00)<<8)|((value>>8)&0xff00)|((value>>24)&0xff));}
static inline int se_inet_addr_import(SeCpu*c){
 uint64_t address=se_winarg(c,0);if(c->error)return c->error;
 if(!address)return se_ws2_ok(c,0xffffffff); /* NULL: INADDR_NONE */
 char text[256];unsigned length;int failure=se_ws2_read_ascii(c,address,sizeof text,&text[0],&length);
 if(failure<0)return c->error;if(failure)return c->error=SE_TARGET;
 /* Decimal numbers-and-dots: up to four fields, the last one packs into the
  * remaining bytes (a.b -> a.b.0.0, a -> raw host order value). */
 uint64_t segments[4]={0,0,0,0};unsigned count=0;int digit=0;
 for(unsigned i=0;i<length;++i){
  char unit=text[i];
  if(unit>='0'&&unit<='9'){if(count>3)return se_ws2_ok(c,0xffffffff);segments[count]=segments[count]*10+(unsigned)(unit-'0');
   if(segments[count]>0xffffff)return se_ws2_ok(c,0xffffffff);digit=1;continue;}
  if(unit=='.'&&digit&&count<3){++count;digit=0;continue;}
  return se_ws2_ok(c,0xffffffff);
 }
 if(!digit)return se_ws2_ok(c,0xffffffff); /* empty, trailing/embedded dot */
 uint32_t packed=0;for(unsigned i=0;i<count;++i){if(segments[i]>255)return se_ws2_ok(c,0xffffffff);packed=(packed<<8)|(uint32_t)segments[i];}
 unsigned remaining=4-count;uint64_t limit=remaining>=4?UINT32_C(0xffffffff):(UINT64_C(1)<<(remaining*8))-1;
 if(segments[count]>limit)return se_ws2_ok(c,0xffffffff);
 for(unsigned i=0;i<remaining;++i)packed=(packed<<8)|(uint32_t)((segments[count]>>(8*(remaining-1-i)))&0xff);
 /* network byte order: the logical a.b.c.d value byte-swapped for storage */
 packed=((packed&0xff)<<24)|((packed&0xff00)<<8)|((packed>>8)&0xff00)|((packed>>24)&0xff);
 return se_ws2_ok(c,packed);
}
static inline int se_inet_ntoa_import(SeCpu*c,SeWs2*s){
 uint32_t address=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!s->inet_scratch||!se_ptr(c,s->inet_scratch,16,1))return c->error;
 char text[16];int length=snprintf(text,sizeof text,"%u.%u.%u.%u",address>>24,(address>>16)&255,(address>>8)&255,address&255);
 if(length<0||length>=16)return c->error=SE_TARGET;
 for(int i=0;i<=length;++i)se_store(c,s->inet_scratch+(uint64_t)i,(uint8_t)text[i],1);
 return c->error?c->error:se_ws2_ok(c,s->inet_scratch); /* thread-static buffer: single slot */
}
static inline int se_setsockopt_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),level=se_winarg(c,1),option=se_winarg(c,2),value=se_winarg(c,3),length=se_winarg(c,4);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 if(!value)return se_ws2_fail(c,10014); /* WSAEFAULT */
 if(level!=0xffff&&level!=6&&level!=17)return se_ws2_fail(c,10022);
 if(level!=0xffff||option!=0x1001&&option!=0x1002&&option!=8&&option!=0x20)return se_ws2_fail(c,10042); /* WSAENOPROTOOPT; SO_REUSEADDR semantics unmodeled */
 if(length!=4||!se_ptr(c,value,4,0))return length!=4?se_ws2_fail(c,10022):c->error;
 se_load(c,value,4);return c->error?c->error:se_ws2_ok(c,0); /* stored options never become observable offline */
}
static inline int se_ioctlsocket_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),command=se_winarg(c,1),argument=se_winarg(c,2);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_socket(s,token);
 SeWs2Socket*socket=index>=0?&s->sockets[index]:NULL;pthread_mutex_unlock(&s->gate);
 if(index<0)return se_ws2_fail(c,10038);
 if(!se_ptr(c,argument,4,1))return c->error;
 if(command==0x8004667e){uint32_t mode=(uint32_t)se_load(c,argument,4);if(c->error)return c->error;
  if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;socket->nonblocking=mode!=0;pthread_mutex_unlock(&s->gate);return se_ws2_ok(c,0);}
 if(command==0x4004667f){se_store(c,argument,0,4);return c->error?c->error:se_ws2_ok(c,0);} /* nothing pending */
 if(command==0x40047307)return c->error=SE_TARGET; /* SIOCATMARK on a never-connected socket: stop */
 return se_ws2_fail(c,10022);
}
static inline int se_wsafd_is_set_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),set=se_winarg(c,1);if(c->error)return c->error;
 if(!set)return se_ws2_ok(c,0);
 uint32_t count=(uint32_t)se_load(c,set,4);if(c->error)return c->error;if(count>SE_WS2_FDS)return se_ws2_ok(c,0);
 for(uint32_t i=0;i<count;++i)if(se_load(c,set+8+(uint64_t)i*8,8)==token)return c->error?c->error:se_ws2_ok(c,1);
 return c->error?c->error:se_ws2_ok(c,0);
}
/* Validate one fd_set against the registry: 0 ok, Winsock error, -1 engine. */
static inline int se_ws2_check_fdset(SeWs2*s,uint32_t count,const uint64_t*fds){
 for(uint32_t i=0;i<count;++i)if(se_ws2_find_socket(s,fds[i])<0)return 10038;
 return SE_OK;
}
static inline int se_select_import(SeCpu*c,SeWs2*s){
 uint64_t read_set=se_winarg(c,1),write_set=se_winarg(c,2),except_set=se_winarg(c,3),timeout=se_winarg(c,4);if(c->error)return c->error;
 (void)se_winarg(c,0);
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 uint32_t counts[3];uint64_t sets[3]={read_set,write_set,except_set};uint64_t fds[3][SE_WS2_FDS];
 for(unsigned which=0;which<3;++which){
  if(!sets[which]){counts[which]=0;continue;}
  counts[which]=(uint32_t)se_load(c,sets[which],4);if(c->error)return c->error;
  if(counts[which]>SE_WS2_FDS)return se_ws2_fail(c,10022);
  for(uint32_t i=0;i<counts[which];++i){fds[which][i]=se_load(c,sets[which]+8+(uint64_t)i*8,8);if(c->error)return c->error;}
 }
 if(!timeout)return c->error=SE_TARGET; /* infinite wait with nothing ready: stop */
 int64_t seconds=(int64_t)(int32_t)se_load(c,timeout,4),micros=(int64_t)(int32_t)se_load(c,timeout+4,4);if(c->error)return c->error;
 if(seconds<0||micros<0||micros>999999)return se_ws2_fail(c,10022);
 int64_t span=seconds*1000000000+micros*1000;if(seconds>SE_WS2_SEC_CAP)return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 for(unsigned which=0;which<3;++which){int failure=se_ws2_check_fdset(s,counts[which],fds[which]);if(failure){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,(uint32_t)failure);}}
 pthread_mutex_unlock(&s->gate);
 if(span)se_ws2_sleep(span); /* honor the timeout exactly, never longer */
 for(unsigned which=0;which<3;++which)if(sets[which])se_store(c,sets[which],0,4);
 return c->error?c->error:se_ws2_ok(c,0); /* nothing is ever ready */
}
static inline int se_wsa_create_event_import(SeCpu*c,SeWs2*s){
 if(!s->startup_refs){se_win_error(c,10093);return se_crt_return(c,0);} /* WSA_INVALID_EVENT */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 if(s->event_count==SE_WS2_MAX_EVENTS||s->sequence==UINT32_MAX){se_capacity_stop64(c,s->sequence==UINT32_MAX?"socket_tokens":"socket_events",s->sequence==UINT32_MAX?s->sequence:s->event_count,s->sequence==UINT32_MAX?UINT32_MAX:SE_WS2_MAX_EVENTS,1);pthread_mutex_unlock(&s->gate);return c->error;}
 uint64_t token=SE_WS2_EVENT_BASE+(++s->sequence);s->events[s->event_count++]=(SeWs2Event){token,1};pthread_mutex_unlock(&s->gate);
 return se_ws2_ok(c,token);
}
static inline int se_wsa_close_event_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_ws2_find_event(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,6);}
 s->events[index]=s->events[--s->event_count];pthread_mutex_unlock(&s->gate);return se_ws2_ok(c,1);
}
static inline int se_wsa_event_select_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),event=se_winarg(c,1),mask=se_winarg(c,2);if(c->error)return c->error;(void)mask;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int socket=se_ws2_find_socket(s,token),handle=event?se_ws2_find_event(s,event):1;
 pthread_mutex_unlock(&s->gate);
 if(socket<0)return se_ws2_fail(c,10038);
 if(handle<0)return se_ws2_fail(c,6);
 return se_ws2_ok(c,0); /* association only; no event can ever be signaled offline */
}
static inline int se_wsa_enum_network_events_import(SeCpu*c,SeWs2*s){
 uint64_t token=se_winarg(c,0),event=se_winarg(c,1),events=se_winarg(c,2);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(!se_ptr(c,events,44,1))return c->error; /* WSANETWORKEVENTS x64: LONG + iErrorCode[10] */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int socket=se_ws2_find_socket(s,token),handle=event?se_ws2_find_event(s,event):1;pthread_mutex_unlock(&s->gate);
 if(socket<0)return se_ws2_fail(c,10038);
 if(handle<0)return se_ws2_fail(c,6);
 for(unsigned i=0;i<44;++i)se_store(c,events+i,0,1); /* no network event was ever recorded */
 return c->error?c->error:se_ws2_ok(c,0);
}
static inline int se_wsa_wait_for_multiple_events_import(SeCpu*c,SeWs2*s){
 uint32_t count=(uint32_t)se_winarg(c,0);uint64_t array=se_winarg(c,1),wait_all=se_winarg(c,2),timeout=se_winarg(c,3),alertable=se_winarg(c,4);if(c->error)return c->error;
 if(!s->startup_refs)return se_ws2_fail(c,10093);
 if(alertable)return c->error=SE_TARGET; /* APC delivery unmodeled */
 if(!count||!array||count>64)return se_ws2_fail(c,87); /* WSA_WAIT_FAILED: invalid parameter */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 for(uint32_t i=0;i<count;++i){uint64_t handle=se_load(c,array+(uint64_t)i*8,8);if(c->error){pthread_mutex_unlock(&s->gate);return c->error;}
  if(se_ws2_find_event(s,handle)<0){pthread_mutex_unlock(&s->gate);return se_ws2_fail(c,6);}}
 pthread_mutex_unlock(&s->gate);
 if(timeout==0xffffffff)return c->error=SE_TARGET; /* WSA_INFINITE: would block forever, nothing signals */
 uint32_t milliseconds=(uint32_t)timeout;if(milliseconds>SE_WS2_SEC_CAP*1000)return c->error=SE_TARGET;
 if(milliseconds)se_ws2_sleep((int64_t)milliseconds*1000000);
 return se_ws2_ok(c,258); /* WSA_WAIT_TIMEOUT: no event is ever set */
}
static inline int se_wsa_async_select_import(SeCpu*c){ /* window-message routing is outside this profile */
 return c->error=SE_TARGET;
}
#endif
