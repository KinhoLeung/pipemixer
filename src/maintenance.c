#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "maintenance.h"
#include "config-store.h"
#include "config.h"
#include "support-archive.h"
#include "sha256.h"
#include "automation-config.h"
#include "automation-document.h"
#include "labels.h"
#include "scene.h"
#include "monitor.h"
#include "route-rules.h"
#include "utils.h"

#define CONFIG_FORMAT "pipemixer.config"
#define DIAGNOSTIC_FORMAT "pipemixer.diagnostics"
static int import_configuration(const char *file,const char *expected,bool apply,bool json,char *error,size_t capacity);
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif
static char *join(const char *a,const char *b){char *p=NULL;if(asprintf(&p,"%s/%s",a,b)<0)return NULL;return p;}
static int sync_directory(const char *path){int fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);if(fd<0)return -errno;int r=fsync(fd)<0?-errno:0;close(fd);return r;}
static void progress(const char *step){if(getenv("PIPEMIXER_MAINTENANCE_PROGRESS")){fprintf(stderr,"PROGRESS %s\n",step);fflush(stderr);}}
static char *default_path(bool diagnostic){
    const char *state=getenv("XDG_STATE_HOME"),*home=getenv("HOME");char *base=NULL,*path=NULL;
    if(state&&*state)base=strdup(state);else if(home&&*home)base=join(home,".local/state");
    if(!base)return NULL;
    char *dir=join(base,diagnostic?"pipemixer/support":"pipemixer/backups");free(base);if(!dir)return NULL;
    int r=config_store_mkdirs(dir);if(r<0){free(dir);errno=-r;return NULL;}
    struct timespec now;clock_gettime(CLOCK_REALTIME,&now);struct tm tm;gmtime_r(&now.tv_sec,&tm);char date[40];strftime(date,sizeof(date),"%Y%m%dT%H%M%SZ",&tm);
    if(asprintf(&path,"%s/%s-%s-%ld-%09ld.tar",dir,diagnostic?"diagnostics":"config",date,(long)getpid(),now.tv_nsec)<0)path=NULL;
    free(dir);return path;
}
static int output_outside_config(const char *output){
    char *copy=strdup(output);if(!copy)return -ENOMEM;char *slash=strrchr(copy,'/'),*parent;
    if(slash){if(slash==copy)slash[1]=0;else *slash=0;parent=realpath(copy,NULL);}else parent=realpath(".",NULL);
    free(copy);if(!parent)return -errno;
    char *base=config_store_parent();if(!base){free(parent);return -errno;}char *canonical=realpath(base,NULL);free(base);
    if(!canonical){free(parent);return -errno;}char *config_root=join(canonical,"pipemixer");free(canonical);if(!config_root){free(parent);return -ENOMEM;}
    size_t n=strlen(config_root);bool within=!strncmp(parent,config_root,n)&&(parent[n]==0||parent[n]=='/');free(parent);free(config_root);return within?-EINVAL:0;
}
static const struct support_file *find_file(const struct support_archive *a,const char *path){for(unsigned i=0;i<a->count;i++)if(!strcmp(a->files[i].path,path))return a->files+i;return NULL;}
struct changes {unsigned added,replaced,removed,unchanged;};
static struct changes differences(const struct support_archive *old,const struct support_archive *next){struct changes d={0};
    for(unsigned i=0;i<next->count;i++){const struct support_file *f=find_file(old,next->files[i].path);if(!f)d.added++;else if(strcmp(f->hash,next->files[i].hash))d.replaced++;else d.unchanged++;}
    for(unsigned i=0;i<old->count;i++)if(!find_file(next,old->files[i].path))d.removed++;
    return d;
}
static void token(const struct support_archive *old,const struct support_archive *next,const char *root,char out[65]){char a[65],b[65];support_archive_digest(old,a);support_archive_digest(next,b);struct sha256 s;sha256_init(&s);sha256_update(&s,a,65);sha256_update(&s,b,65);sha256_update(&s,root,strlen(root)+1);sha256_finish(&s,out);}
static void print_receipt(const char *op,const char *path,const char *backup,const char *expected,const struct support_archive *old,const struct support_archive *next,bool json){
    struct changes d=old&&next?differences(old,next):(struct changes){0};
    if(json){char *q=json_quote(path),*b=backup?json_quote(backup):strdup("null"),*t=expected?json_quote(expected):strdup("null");
        printf("{\"operation\":\"%s\",\"path\":%s,\"backup\":%s,\"token\":%s,\"added\":%u,\"replaced\":%u,\"removed\":%u,\"unchanged\":%u,\"changes\":[",op,q,b,t,d.added,d.replaced,d.removed,d.unchanged);free(q);free(b);free(t);bool comma=false;
        if(old&&next)for(unsigned pass=0;pass<2;pass++){const struct support_archive *a=pass?old:next,*other=pass?next:old;
            for(unsigned i=0;i<a->count;i++){const struct support_file *f=find_file(other,a->files[i].path);const char *action=pass?(f?NULL:"remove"):!f?"add":strcmp(f->hash,a->files[i].hash)?"replace":NULL;if(!action)continue;
                q=json_quote(a->files[i].path+7);printf("%s{\"path\":%s,\"action\":\"%s\"}",comma?",":"",q,action);comma=true;free(q);}}
        puts("]}");
    }else{printf("%s: %s\n",op,path);if(old&&next){printf("add %u, replace %u, remove %u, unchanged %u\n",d.added,d.replaced,d.removed,d.unchanged);for(unsigned pass=0;pass<2;pass++){const struct support_archive *a=pass?old:next,*other=pass?next:old;
            for(unsigned i=0;i<a->count;i++){const struct support_file *f=find_file(other,a->files[i].path);const char *action=pass?(f?NULL:"remove"):!f?"add":strcmp(f->hash,a->files[i].hash)?"replace":NULL;if(action)printf("%s %s\n",action,a->files[i].path+7);}}}
        if(expected)printf("preview token: %s\n",expected);
        if(backup)printf("previous configuration: %s\n",backup);
    }
}
static int validate_tree(const char *stage,const struct support_archive *a,char *error,size_t capacity){
    if(setenv("XDG_CONFIG_HOME",stage,1)<0)return -errno;
    char *root=join(stage,"pipemixer");if(!root)return -ENOMEM;int r=0;
    const char *entries[]={"pipemixer.ini","startup-scene","scene-backup.json","automation.json","automation-enabled","scenes","rules","monitors","labels"};
    for(unsigned i=0;i<sizeof(entries)/sizeof(*entries)&&!r;i++){
        char *path=join(root,entries[i]);if(!path){r=-ENOMEM;break;}struct stat st;int found=lstat(path,&st);free(path);
        if(found<0){if(errno!=ENOENT)r=-errno;}
        else if((i<5&&!S_ISREG(st.st_mode))||(i>=5&&!S_ISDIR(st.st_mode))){r=-EINVAL;snprintf(error,capacity,"Invalid configuration entry type: %s",entries[i]);}
    }
    for(unsigned i=0;i<a->count&&!r;i++){
        const char *name=a->files[i].path+7;char *path=join(root,name);if(!path){r=-ENOMEM;break;}
        if(!strcmp(name,"pipemixer.ini")){if(!load_config(path)){snprintf(error,capacity,"Invalid pipemixer.ini");r=-EINVAL;}}
        else if(!strncmp(name,"scenes/",7)&&strlen(name)>12&&!strcmp(name+strlen(name)-5,".json")){
            size_t n=strlen(name+7);char *id=n>5?strndup(name+7,n-5):NULL;
            if(!id||!labels_valid_id(id)){snprintf(error,capacity,"Invalid scene file name: %s",name);r=-EINVAL;}else r=scene_validate_file(path,error,capacity);free(id);
        }else if(!strcmp(name,"scene-backup.json"))r=scene_validate_file(path,error,capacity);
        else if(!strcmp(name,"automation.json")){struct auto_config *c=NULL;r=automation_config_load(path,&c,error,capacity);automation_config_free(c);}
        else if(!strcmp(name,"automation-enabled")){const struct support_file *f=a->files+i;if(!((f->size==3&&!memcmp(f->data,"on\n",3))||(f->size==4&&!memcmp(f->data,"off\n",4)))){snprintf(error,capacity,"Invalid automation startup preference");r=-EINVAL;}}
        else if(!strncmp(name,"labels/",7)&&strlen(name)>12&&!strcmp(name+strlen(name)-5,".json")){
            const char *dot=strchr(name+7,'.');size_t n=strlen(name);char *kind=dot?strndup(name+7,dot-name-7):NULL,*id=dot&&n>(size_t)(dot-name)+6?strndup(dot+1,n-(dot-name)-6):NULL;struct object_label label;
            if(!kind||!id||strcmp(name+n-5,".json")||!labels_valid_kind(kind)||!labels_valid_id(id)){snprintf(error,capacity,"Invalid label file: %s",name);r=-EINVAL;}else r=labels_read(kind,id,&label);free(kind);free(id);
        }
        free(path);if(r<0&&!*error)snprintf(error,capacity,"Invalid configuration: %s",name);
    }
    struct route_rule *rules=NULL;struct monitor *monitors=NULL;unsigned n_rules=0,n_monitors=0;
    if(!r)r=route_rules_load(&rules,&n_rules,error,capacity);
    if(!r)r=monitors_load(&monitors,&n_monitors,error,capacity);
    if(!r)r=monitors_append_rules(monitors,n_monitors,&rules,&n_rules,error,capacity);
    route_rules_free(rules,n_rules);monitors_free(monitors,n_monitors);
    if(!r){char *startup=scene_startup_get();if(!startup){r=-errno;snprintf(error,capacity,"Invalid startup scene selection");}else if(strcmp(startup,"off"))r=scene_validate(startup,error,capacity);free(startup);}
    free(root);return r;
}
static uint64_t milliseconds(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;}
static int command_report(struct support_archive *a,const char *name,char *const args[],unsigned timeout){
    int fds[2];if(pipe2(fds,O_CLOEXEC|O_NONBLOCK)<0)return -errno;pid_t pid=fork();if(pid<0){int r=-errno;close(fds[0]);close(fds[1]);return r;}
    if(!pid){close(fds[0]);fcntl(fds[1],F_SETFL,fcntl(fds[1],F_GETFL)&~O_NONBLOCK);dup2(fds[1],STDOUT_FILENO);dup2(fds[1],STDERR_FILENO);close(fds[1]);execv("/proc/self/exe",args);_exit(127);}
    close(fds[1]);char *output=calloc(128*1024+1,1);if(!output){close(fds[0]);kill(pid,SIGKILL);waitpid(pid,NULL,0);return -ENOMEM;}
    size_t used=0;bool truncated=false,timed_out=false,ended=false;int status=0;uint64_t deadline=milliseconds()+timeout;
    while(!ended){char data[4096];ssize_t got;
        while((got=read(fds[0],data,sizeof(data)))>0){size_t n=got;if(n>128*1024-used){n=128*1024-used;truncated=true;}memcpy(output+used,data,n);used+=n;}
        pid_t done=waitpid(pid,&status,WNOHANG);if(done==pid){ended=true;continue;}if(done<0&&errno!=EINTR){ended=true;status=1<<8;continue;}
        if(milliseconds()>=deadline){timed_out=true;kill(pid,SIGKILL);while(waitpid(pid,&status,0)<0&&errno==EINTR){};ended=true;continue;}
        struct pollfd p={.fd=fds[0],.events=POLLIN};poll(&p,1,25);
    }
    for(;;){char data[4096];ssize_t n=read(fds[0],data,sizeof(data));if(n<=0)break;size_t copy=n;if(copy>128*1024-used){copy=128*1024-used;truncated=true;}memcpy(output+used,data,copy);used+=copy;}
    close(fds[0]);output[used]=0;
    char *raw=NULL;size_t size=0;FILE *out=open_memstream(&raw,&size);if(!out){free(output);return -errno;}
    char *quoted=json_quote(output);fprintf(out,"{\"exit_status\":%d,\"timed_out\":%s,\"truncated\":%s,\"output\":%s}\n",WIFEXITED(status)?WEXITSTATUS(status):128+(WIFSIGNALED(status)?WTERMSIG(status):0),timed_out?"true":"false",truncated?"true":"false",quoted);free(quoted);free(output);int r=fclose(out)?-errno:0;
    if(!r)r=support_archive_add(a,name,raw,size);
    free(raw);return r;
}
static int add_system_file(struct support_archive *a,const char *source,const char *name,bool tail){
    int fd=open(source,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);if(fd<0){char reason[128];int n=snprintf(reason,sizeof(reason),"unavailable: %s\n",strerror(errno));return support_archive_add(a,name,reason,n);}
    struct stat st;if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)){close(fd);return -EINVAL;}
    if(tail&&st.st_size>65536)lseek(fd,st.st_size-65536,SEEK_SET);
    char data[65537];size_t used=0;while(used<65536){ssize_t n=read(fd,data+used,65536-used);if(n<0&&errno==EINTR)continue;if(n<=0)break;used+=n;}close(fd);return support_archive_add(a,name,data,used);
}
static int collect_diagnostics(struct support_archive *a){
    struct utsname u;if(uname(&u)<0)memset(&u,0,sizeof(u));char info[1024];int bytes=snprintf(info,sizeof(info),"UTC epoch: %lld\nSystem: %s %s %s %s\nUID: %ld\nConfiguration: config/\nReports: bounded read-only commands, system files, up to 16 application log tails\nAudio recordings and process environments are not included.\n",(long long)time(NULL),u.sysname,u.nodename,u.release,u.machine,(long)getuid());
    int r=support_archive_add(a,"README.txt",info,bytes);if(r<0)return r;
    const struct {const char *name,*command,*argument;} commands[]={
        {"version","--version",NULL},{"graph","list","graph"},{"diagnostics","diagnostics","500"},
        {"routing-rules","list-route-rules",NULL},{"monitors","list-monitors",NULL},{"automation","automation-status",NULL},
        {"history","list-history",NULL},{"playback","playback-status",NULL},{"recovery","recovery-status",NULL},
        {"default-sink","get-default","sink"},{"default-source","get-default","source"},
    };
    for(unsigned i=0;i<sizeof(commands)/sizeof(*commands)&&!r;i++){
        progress(commands[i].name);char path[128];snprintf(path,sizeof(path),"reports/%s.json",commands[i].name);
        char *args[]={"pipemixer","--json","--timeout","1800",(char *)commands[i].command,(char *)commands[i].argument,NULL};
        r=command_report(a,path,args,2400);
    }
    const struct {const char *source,*name;} files[]={
        {"/proc/meminfo","meminfo"},{"/proc/cpuinfo","cpuinfo"},{"/proc/uptime","uptime"},{"/proc/loadavg","loadavg"},
        {"/proc/version","kernel-version"},{"/proc/self/status","collector-status"},{"/proc/self/limits","collector-limits"},{"/etc/os-release","os-release"},
    };
    for(unsigned i=0;i<sizeof(files)/sizeof(*files)&&!r;i++){char path[128];snprintf(path,sizeof(path),"system/%s.txt",files[i].name);r=add_system_file(a,files[i].source,path,false);}
    const char *runtime=getenv("XDG_RUNTIME_DIR")?:"/tmp";DIR *dir=opendir(runtime);unsigned logs=0;
    if(dir){struct dirent *entry;while(!r&&logs<16&&(entry=readdir(dir))){size_t n=strlen(entry->d_name);if(n<15||strncmp(entry->d_name,"pipemixer-",10)||strcmp(entry->d_name+n-4,".log"))continue;
            struct stat st;if(fstatat(dirfd(dir),entry->d_name,&st,AT_SYMLINK_NOFOLLOW)<0||!S_ISREG(st.st_mode)||st.st_uid!=getuid())continue;
            char *source=join(runtime,entry->d_name),*name=join("logs",entry->d_name);if(!source||!name)r=-ENOMEM;else r=add_system_file(a,source,name,true);free(source);free(name);logs++;}closedir(dir);}
    return r;
}
int maintenance_cli(const char *operation,const char *path,const char *expected,bool json){
    char error[512]={0};int r=0;bool preview=!strcmp(operation,"preview-config-import"),apply=!strcmp(operation,"import-config"),diagnostic=!strcmp(operation,"diagnostic-package");
    if(preview||apply)r=import_configuration(path,expected,apply,json,error,sizeof(error));
    else{
        char *parent=config_store_parent(),*root=parent?join(parent,"pipemixer"):NULL,*output=path?strdup(path):default_path(diagnostic);struct support_archive a={0};
        if(!root||!output)r=-(errno?:ENOMEM);
        bool config_failure=false;int guard=-1;
        if(!r){guard=config_store_lock(true);if(guard<0){r=guard;config_failure=true;}}
        if(root&&output){int boundary=output_outside_config(output);if(boundary<0){r=boundary;config_failure=false;}}
        if(!r){progress("Reading configuration");r=support_archive_capture_prefix(&a,root,"config");config_failure=r<0;}
        if(r<0&&diagnostic&&config_failure){char text[256];int n=snprintf(text,sizeof(text),"Configuration capture is incomplete: %s\n",strerror(-r));r=support_archive_add(&a,"reports/configuration-error.txt",text,n);}
        if(guard>=0){close(guard);guard=-1;}
        if(!r&&diagnostic)r=collect_diagnostics(&a);
        if(!r){progress("Writing package");r=support_archive_write(&a,diagnostic?DIAGNOSTIC_FORMAT:CONFIG_FORMAT,output);}
        if(!r)print_receipt(operation,output,NULL,NULL,NULL,NULL,json);
        free(parent);free(root);free(output);support_archive_free(&a);
    }
    if(r<0){fprintf(stderr,"pipemixer: %s%s%s\n",*error?error:operation,*error?"":": ",*error?"":strerror(-r));return r==-ESTALE||r==-EBUSY?4:3;}return 0;
}
static int validate_stage(const char *stage,const struct support_archive *a,char *error,size_t capacity){
    int pipefd[2];if(pipe2(pipefd,O_CLOEXEC)<0)return -errno;pid_t pid=fork();if(pid<0){int r=-errno;close(pipefd[0]);close(pipefd[1]);return r;}
    if(!pid){close(pipefd[0]);char reason[512]={0};int r=validate_tree(stage,a,reason,sizeof(reason));if(r<0){if(!*reason)snprintf(reason,sizeof(reason),"Configuration validation failed: %s",strerror(-r));ssize_t sent=write(pipefd[1],reason,strlen(reason));(void)sent;}close(pipefd[1]);_exit(r<0?1:0);}
    close(pipefd[1]);size_t used=0;while(used+1<capacity){ssize_t n=read(pipefd[0],error+used,capacity-used-1);if(n<0&&errno==EINTR)continue;if(n<=0)break;used+=n;}error[used]=0;close(pipefd[0]);int status;while(waitpid(pid,&status,0)<0)if(errno!=EINTR)return -errno;return WIFEXITED(status)&&!WEXITSTATUS(status)?0:-EINVAL;
}
static int import_configuration(const char *file,const char *expected,bool apply,bool json,char *error,size_t capacity){
    struct support_archive old={0},next={0};char *parent=NULL,*root=NULL,*stage=NULL,*candidate=NULL,*backup=NULL;int r=support_archive_read(&next,CONFIG_FORMAT,file),guard=-1,scene=-1;
    sigset_t saved_mask;bool signals_blocked=false;
    if(r<0){snprintf(error,capacity,"Invalid configuration bundle or SHA-256 mismatch: %s",strerror(-r));goto done;}
    for(unsigned i=0;i<next.count;i++){
        const char *p=next.files[i].path;
        if(strncmp(p,"config/",7)||!support_config_path(p+7)){r=-EINVAL;snprintf(error,capacity,"Bundle contains an unsupported configuration path");goto done;}
    }
    guard=config_store_lock(true);if(guard<0){r=guard;goto done;}parent=config_store_parent();if(!parent){r=-errno;goto done;}
    char *canonical=realpath(parent,NULL);if(!canonical){r=-errno;goto done;}free(parent);parent=canonical;root=join(parent,"pipemixer");if(!root){r=-ENOMEM;goto done;}
    r=support_archive_capture_prefix(&old,root,"config");if(r<0)goto done;
    char current[65];token(&old,&next,root,current);if(expected&&strcmp(current,expected)){r=-ESTALE;snprintf(error,capacity,"Configuration or bundle changed after preview; preview again");goto done;}
    stage=join(parent,".pipemixer-import-XXXXXX");if(!stage){r=-ENOMEM;goto done;}if(!mkdtemp(stage)){r=-errno;free(stage);stage=NULL;goto done;}
    char *incoming=join(stage,"config");candidate=join(stage,"pipemixer");if(!incoming||!candidate){free(incoming);r=-ENOMEM;goto done;}
    if(mkdir(incoming,0700)<0)r=-errno;
    if(!r)r=support_archive_extract(&next,stage);
    if(!r&&rename(incoming,candidate)<0)r=-errno;
    free(incoming);if(!r)r=sync_directory(stage);if(r<0)goto done;
    progress("Validating configuration");r=validate_stage(stage,&next,error,capacity);if(r<0)goto done;
    struct changes d=differences(&old,&next);if(!apply||!(d.added+d.replaced+d.removed)){print_receipt(apply?"import-config":"preview-config-import",file,NULL,current,&old,&next,json);goto done;}
    char *lock=join(getenv("XDG_RUNTIME_DIR")?:"/tmp","pipemixer-scene.lock");if(!lock){r=-ENOMEM;goto done;}scene=open(lock,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);free(lock);if(scene<0){r=-errno;goto done;}
    for(unsigned attempt=0;;attempt++){
        if(flock(scene,LOCK_EX|LOCK_NB)==0)break;
        if(errno!=EWOULDBLOCK||attempt==20){r=-EBUSY;snprintf(error,capacity,"A scene or audio operation is active; retry after it finishes");goto done;}usleep(5000);
    }
    /* Parent lock covers all supported writers. Recheck exact bytes before
     * exchange as a fence against tools which do not participate in locking. */
    struct support_archive recheck={0};r=support_archive_capture_prefix(&recheck,root,"config");char after[65];token(&recheck,&next,root,after);support_archive_free(&recheck);
    if(!r&&strcmp(current,after)){r=-ESTALE;snprintf(error,capacity,"Configuration changed during validation; preview again");}if(r<0)goto done;
    progress("Replacing configuration");
    struct stat st;bool existed=lstat(root,&st)==0;if(!existed&&errno!=ENOENT){r=-errno;goto done;}
    if(existed&&!S_ISDIR(st.st_mode)){r=-ENOTDIR;goto done;}
    sigset_t mask;sigemptyset(&mask);sigaddset(&mask,SIGINT);sigaddset(&mask,SIGTERM);sigaddset(&mask,SIGHUP);
    if(sigprocmask(SIG_BLOCK,&mask,&saved_mask)<0){r=-errno;goto done;}signals_blocked=true;
    if(!existed){if(rename(candidate,root)<0)r=-errno;else if((r=sync_directory(parent))<0){if(rename(root,candidate)<0)snprintf(error,capacity,"Directory sync failed; configuration retained at %s",root);}}
    else{
        if(asprintf(&backup,"%s/pipemixer.before-import-%ld-%s",parent,(long)time(NULL),strrchr(stage,'-')+1)<0){r=-ENOMEM;goto done;}
        if(syscall(SYS_renameat2,AT_FDCWD,root,AT_FDCWD,candidate,RENAME_EXCHANGE)<0){r=-errno;goto done;}
        if(rename(candidate,backup)<0){r=-errno;if(syscall(SYS_renameat2,AT_FDCWD,root,AT_FDCWD,candidate,RENAME_EXCHANGE)<0){snprintf(error,capacity,"Import finalization failed; previous configuration retained at %s",candidate);free(stage);stage=NULL;}goto done;}
        r=sync_directory(parent);
        if(r<0){if(syscall(SYS_renameat2,AT_FDCWD,root,AT_FDCWD,backup,RENAME_EXCHANGE)<0)snprintf(error,capacity,"Directory sync failed; previous configuration retained at %s",backup);else{sync_directory(parent);snprintf(error,capacity,"Directory sync failed; previous configuration restored; candidate retained at %s",backup);}goto done;}
    }
    if(!r)print_receipt("import-config",file,existed?backup:NULL,current,&old,&next,json);
done:if(scene>=0)close(scene);if(stage)support_remove_tree(stage);if(guard>=0)close(guard);support_archive_free(&old);support_archive_free(&next);free(parent);free(root);free(stage);free(candidate);free(backup);
    if(signals_blocked){fflush(stdout);sigprocmask(SIG_SETMASK,&saved_mask,NULL);}return r;
}
