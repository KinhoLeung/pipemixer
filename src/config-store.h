#pragma once
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* Stable lock outside the exchanged configuration directory. Short writers
 * share this lock and retain their existing per-document serialization. */
static inline char *config_store_parent(void) {
    const char *root=getenv("XDG_CONFIG_HOME"),*home=getenv("HOME");char *path=NULL;
    if(root&&*root)path=strdup(root);
    else if(home&&*home){size_t n=strlen(home)+9;path=malloc(n);if(path)snprintf(path,n,"%s/.config",home);}
    else errno=ENOENT;
    return path;
}
static inline int config_store_mkdirs(const char *path) {
    char *copy=strdup(path);if(!copy)return -ENOMEM;int r=0;
    for(char *p=copy+1;;p++){
        if(*p&&*p!='/')continue;
        char saved=*p;*p=0;struct stat st;
        if(mkdir(copy,0700)<0&&errno!=EEXIST){r=-errno;break;}
        if(stat(copy,&st)<0||!S_ISDIR(st.st_mode)){r=-ENOTDIR;break;}
        *p=saved;if(!saved)break;
    }
    free(copy);return r;
}
static inline int config_store_lock(bool exclusive) {
    char *base=config_store_parent();if(!base)return -errno;
    int r=config_store_mkdirs(base);if(r<0){free(base);return r;}
    size_t n=strlen(base)+32;char *path=malloc(n);if(!path){free(base);return -ENOMEM;}
    snprintf(path,n,"%s/.pipemixer-config.lock",base);free(base);
    int fd=open(path,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK,0600);free(path);
    if(fd<0)return -errno;
    struct stat st;
    if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_uid!=getuid()){close(fd);return -EINVAL;}
    if(flock(fd,(exclusive?LOCK_EX:LOCK_SH)|LOCK_NB)<0){r=errno==EWOULDBLOCK?-EBUSY:-errno;close(fd);return r;}
    return fd;
}
static inline void config_store_unlock(int *fd){if(*fd>=0)close(*fd);}
#define CONFIG_WRITE_GUARD() \
    int config_guard __attribute__((cleanup(config_store_unlock)))=config_store_lock(false); \
    if(config_guard<0)return config_guard
