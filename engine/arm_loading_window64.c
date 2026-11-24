/* Private headless loading observer. No input, priorities, affinity, or guest
 * memory access. Run in a fresh owned directory; argv[3..] is the child.
 * Completion counts require a logged native-read capture, not a generated root.
 * CPU/guest counters remain diagnostic; an elapsed cap is not a guest stop. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void){struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))exit(2);return(uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static uint64_t cpu_ticks(pid_t pid){
 char name[80],line[8192];snprintf(name,sizeof name,"/proc/%d/stat",pid);
 FILE*f=fopen(name,"r");if(!f)return 0;
 char*got=fgets(line,sizeof line,f);fclose(f);if(!got)return 0;
 char*p=strrchr(line,')');if(!p)return 0;p+=2;uint64_t sum=0;char*save;
 for(unsigned i=3;i<=15;++i){char*s=strtok_r(i==3?p:NULL," ",&save);if(!s)return 0;if(i==14||i==15)sum+=strtoull(s,NULL,10);}
 return sum;
}
static unsigned consume(char*buffer,size_t*used){
 const char*marker="capture=native-read-";char*cursor=buffer;unsigned count=0;
 for(;;){char*p=strstr(cursor,marker);if(!p)break;char*q=p+strlen(marker);if(*q<'0'||*q>'9')break;
  while(*q>='0'&&*q<='9')++q;if(strncmp(q,".bin",4))break;
  ++count;cursor=q+4;
 }
 size_t begin=(size_t)(cursor-buffer);if(*used-begin>128)begin=*used-128;
 memmove(buffer,buffer+begin,*used-begin);*used-=begin;buffer[*used]=0;return count;
}
int main(int argc,char**argv){
 if(argc<4)return 2;char*end;unsigned long cap=strtoul(argv[1],&end,10);if(*end||!cap||cap>1800)return 2;
 unsigned long target=strtoul(argv[2],&end,10);if(*end||!target||target>1000000)return 2;
 int log=open("driver.log",O_CREAT|O_EXCL|O_RDWR,0600);if(log<0)return 2;
 int out=open("stdout.log",O_CREAT|O_EXCL|O_WRONLY,0600);if(out<0)return 2;
 FILE*metrics=fopen("window.csv","wx");if(!metrics)return 2;
 fputs("elapsed_s,captured_reads,process_cpu_ticks\n",metrics);
 if(fflush(metrics))return 2;uint64_t started=now_ns(),at_target=0;pid_t child=fork();if(child<0)return 2;
 if(!child){if(setsid()<0)_exit(125);if(dup2(log,2)<0||dup2(out,1)<0)_exit(125);close(log);close(out);fclose(metrics);execvp(argv[3],argv+3);_exit(126);}
 int status=0;close(out);close(log);log=open("driver.log",O_RDONLY);if(log<0){kill(child,SIGKILL);waitpid(child,&status,0);return 2;}char buffer[65665]={0};size_t used=0;uint64_t reads=0;int capped=0;unsigned iterations=0;
 for(;;){
  pid_t done=waitpid(child,&status,WNOHANG);if(done<0)return 2;
  ssize_t n;while((n=read(log,buffer+used,65536))>0){used+=(size_t)n;buffer[used]=0;reads+=consume(buffer,&used);}
  if(n<0&&errno!=EINTR){kill(child,SIGKILL);waitpid(child,&status,0);return 2;}
  uint64_t current=now_ns();if(!at_target&&reads>=target)at_target=current-started;
  if(iterations++%5==0){fprintf(metrics,"%.6f,%"PRIu64",%"PRIu64"\n",(current-started)/1e9,reads,cpu_ticks(child));fflush(metrics);}
  if(done==child)break;
  if(current-started>=(uint64_t)cap*1000000000){capped=1;if(getpgid(child)==child)kill(-child,SIGKILL);kill(child,SIGKILL);if(waitpid(child,&status,0)!=child)return 2;break;}
  struct timespec pause={0,200000000};nanosleep(&pause,NULL);
 }
 close(log);fclose(metrics);FILE*result=fopen("window.json","wx");if(!result)return 2;
 fprintf(result,"{\"wall_seconds\":%.6f,\"captured_reads_observed\":%"PRIu64",\"fixed_read_count\":%lu,\"target_seconds\":",(now_ns()-started)/1e9,reads,target);
 if(at_target)fprintf(result,"%.6f",at_target/1e9);else fputs("null",result);
 fprintf(result,",\"poll_interval_seconds\":0.2,\"deadline_censored\":%s,\"child_exit\":%d,\"child_signal\":%d,\"clock_ticks_per_second\":%ld}\n",capped?"true":"false",WIFEXITED(status)?WEXITSTATUS(status):-1,WIFSIGNALED(status)?WTERMSIG(status):0,sysconf(_SC_CLK_TCK));
 if(fclose(result))return 2;return 0;
}
