/* Test-only preload: fail a directory fsync after exchange, or the backup
 * rename. The application contains no environment-driven fault switches. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int fsync(int fd){
    static int (*original)(int);if(!original)original=dlsym(RTLD_NEXT,"fsync");
    const char *mode=getenv("PIPEMIXER_FAULT"),*root=getenv("XDG_CONFIG_HOME");
    if(mode&&root&&!strcmp(mode,"directory-sync")){
        char link[64],path[PATH_MAX];snprintf(link,sizeof(link),"/proc/self/fd/%d",fd);ssize_t n=readlink(link,path,sizeof(path)-1);
        if(n>0){path[n]=0;if(!strcmp(path,root)){unsetenv("PIPEMIXER_FAULT");errno=EIO;return -1;}}
    }
    return original(fd);
}
int rename(const char *from,const char *to){
    static int (*original)(const char *,const char *);if(!original)original=dlsym(RTLD_NEXT,"rename");
    const char *mode=getenv("PIPEMIXER_FAULT");
    if(mode&&!strcmp(mode,"backup-rename")&&strstr(from,"/.pipemixer-import-")&&strstr(to,"/pipemixer.before-import-")){unsetenv("PIPEMIXER_FAULT");errno=EIO;return -1;}
    return original(from,to);
}
