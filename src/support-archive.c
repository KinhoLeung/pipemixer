#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "support-archive.h"
#include "sha256.h"
#include "automation-document.h"

static bool valid_utf8(const unsigned char *p){
    while(*p){unsigned code,n,minimum;
        if(*p<0x80){p++;continue;}
        if(*p>=0xc2&&*p<=0xdf){code=*p++&31;n=1;minimum=0x80;}
        else if(*p>=0xe0&&*p<=0xef){code=*p++&15;n=2;minimum=0x800;}
        else if(*p>=0xf0&&*p<=0xf4){code=*p++&7;n=3;minimum=0x10000;}
        else return false;
        while(n--){if((*p&0xc0)!=0x80)return false;code=(code<<6)|(*p++&63);}
        if(code<minimum||code>0x10ffff||(code>=0xd800&&code<=0xdfff))return false;
    }return true;
}
static bool valid_path(const char *path){
    if(!path||!*path||*path=='/'||strlen(path)>240)return false;
    if(!valid_utf8((const unsigned char *)path))return false;
    unsigned depth=0;
    for(const char *p=path;*p;){const char *end=strchr(p,'/');size_t n=end?(size_t)(end-p):strlen(p);
        if(!n||n>100||(n==1&&*p=='.')||(n==2&&!strncmp(p,"..",2)))return false;
        for(size_t i=0;i<n;i++)if((unsigned char)p[i]<32||p[i]=='\\'||(unsigned char)p[i]==127)return false;
        if(!end)return true;
        if(++depth>9)return false;
        p=end+1;
    }return false;
}
static int compare(const void *x,const void *y){return strcmp(((const struct support_file *)x)->path,((const struct support_file *)y)->path);}
void support_archive_free(struct support_archive *a){for(unsigned i=0;i<a->count;i++){free(a->files[i].path);free(a->files[i].data);}free(a->files);*a=(struct support_archive){0};}
int support_archive_add(struct support_archive *a,const char *path,const void *data,size_t size){
    if(!valid_path(path)||size>SUPPORT_FILE_LIMIT||size>SUPPORT_TOTAL_LIMIT-a->total||a->count==SUPPORT_COUNT_LIMIT)return -E2BIG;
    for(unsigned i=0;i<a->count;i++)if(!strcmp(a->files[i].path,path))return -EEXIST;
    struct support_file f={.path=strdup(path),.data=malloc(size+1),.size=size};
    if(!f.path||!f.data){free(f.path);free(f.data);return -ENOMEM;}
    if(size)memcpy(f.data,data,size);
    f.data[size]=0;sha256_hex(f.data,size,f.hash);
    struct support_file *files=realloc(a->files,(a->count+1)*sizeof(*files));if(!files){free(f.path);free(f.data);return -ENOMEM;}
    a->files=files;a->files[a->count++]=f;a->total+=size;return 0;
}
static int read_exact(int fd,void *data,size_t size){unsigned char *p=data;while(size){ssize_t n=read(fd,p,size);if(n<0&&errno==EINTR)continue;if(n<=0)return n<0?-errno:-EINVAL;p+=n;size-=n;}return 0;}
static int write_exact(int fd,const void *data,size_t size){const unsigned char *p=data;while(size){ssize_t n=write(fd,p,size);if(n<0&&errno==EINTR)continue;if(n<=0)return n<0?-errno:-EIO;p+=n;size-=n;}return 0;}
static bool transient(const char *name){size_t n=strlen(name);return !strcmp(name,".lock")||(n>5&&!strcmp(name+n-5,".lock"))||strstr(name,".tmp-")||!strncmp(name,".label-",7);}
bool support_config_path(const char *path){
    if(!valid_path(path))return false;
    unsigned depth=0;for(const char *p=path;*p;p++)if(*p=='/'&&++depth>8)return false;
    for(const char *p=path;*p;){const char *slash=strchr(p,'/');size_t n=slash?(size_t)(slash-p):strlen(p);char part[101];memcpy(part,p,n);part[n]=0;
        if(transient(part))return false;
        if(!slash)break;
        p=slash+1;
    }return true;
}
static int capture_directory(struct support_archive *a,int fd,const char *prefix,unsigned depth){
    if(depth>8)return -E2BIG;
    int copy=dup(fd);if(copy<0)return -errno;DIR *dir=fdopendir(copy);if(!dir){close(copy);return -errno;}
    int r=0;struct dirent *entry;
    for(;;){errno=0;entry=readdir(dir);if(!entry){if(errno)r=-errno;break;}
        if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,"..")||transient(entry->d_name))continue;
        char path[256];int n=snprintf(path,sizeof(path),"%s%s%s",prefix,*prefix?"/":"",entry->d_name);
        if(n<0||n>240||!valid_path(path)){r=-ENAMETOOLONG;break;}
        struct stat st,after;if(fstatat(fd,entry->d_name,&st,AT_SYMLINK_NOFOLLOW)<0){r=-errno;break;}
        if(S_ISDIR(st.st_mode)){
            int child=openat(fd,entry->d_name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(child<0){r=-errno;break;}
            r=capture_directory(a,child,path,depth+1);close(child);
        }else if(S_ISREG(st.st_mode)){
            if(st.st_size<0||st.st_size>SUPPORT_FILE_LIMIT||st.st_size>SUPPORT_TOTAL_LIMIT-a->total){r=-E2BIG;break;}
            int f=openat(fd,entry->d_name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);if(f<0){r=-errno;break;}
            if(fstat(f,&after)<0||after.st_ino!=st.st_ino||after.st_dev!=st.st_dev||after.st_size!=st.st_size){close(f);r=-ESTALE;break;}
            unsigned char *data=malloc(st.st_size+1);if(!data){close(f);r=-ENOMEM;break;}
            r=read_exact(f,data,st.st_size);
            if(!r&&(fstat(f,&after)<0||after.st_size!=st.st_size||after.st_mtim.tv_sec!=st.st_mtim.tv_sec||after.st_mtim.tv_nsec!=st.st_mtim.tv_nsec||after.st_ctim.tv_sec!=st.st_ctim.tv_sec||after.st_ctim.tv_nsec!=st.st_ctim.tv_nsec))r=-ESTALE;
            if(!r)r=support_archive_add(a,path,data,st.st_size);
            free(data);close(f);
        }else r=-EINVAL;
        if(r<0)break;
    }
    closedir(dir);return r;
}
int support_archive_capture_prefix(struct support_archive *a,const char *directory,const char *prefix){
    int fd=open(directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return errno==ENOENT?0:-errno;
    int r=capture_directory(a,fd,prefix,0);close(fd);if(a->count>1)qsort(a->files,a->count,sizeof(*a->files),compare);return r;
}
int support_archive_capture(struct support_archive *a,const char *directory){return support_archive_capture_prefix(a,directory,"");}
void support_archive_digest(const struct support_archive *a,char hex[65]){struct sha256 s;sha256_init(&s);for(unsigned i=0;i<a->count;i++){sha256_update(&s,a->files[i].path,strlen(a->files[i].path)+1);sha256_update(&s,a->files[i].hash,65);}sha256_finish(&s,hex);}
static int tar_entry(int fd,const char *path,const void *data,size_t size){
    unsigned char header[512]={0},zero[512]={0};size_t n=strlen(path);
    if(n<=100)memcpy(header,path,n);
    else{const char *slash=strrchr(path,'/');if(!slash||slash-path>155||strlen(slash+1)>100)return -ENAMETOOLONG;memcpy(header,slash+1,strlen(slash+1));memcpy(header+345,path,slash-path);}
    snprintf((char *)header+100,8,"%07o",0600);snprintf((char *)header+108,8,"%07o",0);snprintf((char *)header+116,8,"%07o",0);
    snprintf((char *)header+124,12,"%011zo",size);snprintf((char *)header+136,12,"%011o",0);memset(header+148,' ',8);header[156]='0';memcpy(header+257,"ustar",5);memcpy(header+263,"00",2);
    unsigned sum=0;for(unsigned i=0;i<512;i++)sum+=header[i];snprintf((char *)header+148,8,"%06o",sum);header[155]=' ';
    int r=write_exact(fd,header,512);if(!r)r=write_exact(fd,data,size);if(!r&&size%512)r=write_exact(fd,zero,512-size%512);return r;
}
static struct auto_json *manifest(const struct support_archive *a,const char *format){
    struct auto_json *doc=auto_json_new(AJ_OBJECT),*files=auto_json_new(AJ_ARRAY);if(!doc||!files){auto_json_free(doc);auto_json_free(files);return NULL;}
    int r=auto_json_set(doc,"format",auto_json_string(format));if(!r)r=auto_json_set(doc,"version",auto_json_number(1));
    if(r<0){auto_json_free(doc);auto_json_free(files);return NULL;}
    for(unsigned i=0;i<a->count;i++){const struct support_file *f=a->files+i;struct auto_json *j=auto_json_new(AJ_OBJECT);if(!j){r=-ENOMEM;break;}
        r=auto_json_set(j,"path",auto_json_string(f->path));if(!r)r=auto_json_set(j,"bytes",auto_json_number(f->size));if(!r)r=auto_json_set(j,"sha256",auto_json_string(f->hash));
        if(r<0){auto_json_free(j);break;}r=auto_json_append(files,j);if(r<0)break;
    }
    if(r<0){auto_json_free(doc);auto_json_free(files);return NULL;}
    if(auto_json_set(doc,"files",files)<0){auto_json_free(doc);return NULL;}return doc;
}
int support_archive_write(struct support_archive *a,const char *format,const char *path){
    if(a->count>1)qsort(a->files,a->count,sizeof(*a->files),compare);
    struct auto_json *doc=manifest(a,format);if(!doc)return -ENOMEM;
    char *raw=NULL;size_t bytes=0;FILE *stream=open_memstream(&raw,&bytes);if(!stream){auto_json_free(doc);return -errno;}auto_json_write(stream,doc);int r=ferror(stream)?-EIO:0;
    if(fclose(stream)&&!r)r=-errno;
    auto_json_free(doc);if(r<0){free(raw);return r;}
    char *temp=NULL;if(asprintf(&temp,"%s.tmp-XXXXXX",path)<0){free(raw);return -ENOMEM;}
    int fd=mkostemp(temp,O_CLOEXEC);if(fd<0){r=-errno;goto done;}
    r=tar_entry(fd,"manifest.json",raw,bytes);for(unsigned i=0;!r&&i<a->count;i++)r=tar_entry(fd,a->files[i].path,a->files[i].data,a->files[i].size);
    unsigned char end[1024]={0};if(!r)r=write_exact(fd,end,sizeof(end));if(!r&&fsync(fd)<0)r=-errno;if(close(fd)<0&&!r)r=-errno;
    if(!r&&link(temp,path)<0)r=-errno;
    if(!r){char *dir=strdup(path);if(!dir)r=-ENOMEM;else{char *slash=strrchr(dir,'/');if(slash){if(slash==dir)slash[1]=0;else *slash=0;}else strcpy(dir,".");int d=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);free(dir);if(d<0)r=-errno;else{if(fsync(d)<0)r=-errno;close(d);}}}
done:unlink(temp);free(temp);free(raw);return r;
}
static bool octal(const unsigned char *p,size_t n,uint64_t *value){*value=0;bool end=false,any=false;for(size_t i=0;i<n;i++){unsigned c=p[i];if(!c||c==' '){end=true;continue;}if(end||c<'0'||c>'7'||*value>(UINT64_MAX-7)/8)return false;any=true;*value=*value*8+c-'0';}return any;}
static bool zeroes(const unsigned char *p,size_t n){for(size_t i=0;i<n;i++)if(p[i])return false;return true;}
static const char *jtext(const struct auto_json *j,const char *key){const struct auto_json *v=auto_json_get(j,key);return v&&v->type==AJ_STRING?v->text:NULL;}
int support_archive_read(struct support_archive *a,const char *format,const char *path){
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);if(fd<0)return -errno;struct stat st;int r=-EINVAL;
    if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<1536||st.st_size>SUPPORT_TOTAL_LIMIT+2*1024*1024)goto done;
    struct auto_json *doc=NULL;const struct auto_json *files=NULL;unsigned entry=0;bool finished=false;size_t consumed=0;
    while(consumed<(size_t)st.st_size){unsigned char h[512],pad[512];if((r=read_exact(fd,h,512))<0)break;consumed+=512;
        if(zeroes(h,512)){if((r=read_exact(fd,pad,512))<0||!zeroes(pad,512)){r=-EINVAL;break;}consumed+=512;
            while(consumed<(size_t)st.st_size){size_t n=(size_t)st.st_size-consumed;if(n>512)n=512;r=read_exact(fd,pad,n);if(r<0||!zeroes(pad,n)){r=-EINVAL;break;}consumed+=n;}
            finished=!r&&doc&&files&&entry==files->count;break;}
        uint64_t checksum,size;unsigned sum=0;for(unsigned i=0;i<512;i++)sum+=i>=148&&i<156?' ':h[i];
        if(!octal(h+148,8,&checksum)||sum!=checksum||memcmp(h+257,"ustar",5)||(h[156]!='0'&&h[156]!=0)||!zeroes(h+157,100)||!octal(h+124,12,&size)||size>SUPPORT_FILE_LIMIT){r=-EINVAL;break;}
        char name[257];size_t prefix=strnlen((char *)h+345,155),leaf=strnlen((char *)h,100);
        if(prefix)snprintf(name,sizeof(name),"%.*s/%.*s",(int)prefix,h+345,(int)leaf,h);else snprintf(name,sizeof(name),"%.*s",(int)leaf,h);
        if(!valid_path(name)||size>(size_t)st.st_size-consumed){r=-EINVAL;break;}
        unsigned char *data=malloc(size+1);if(!data){r=-ENOMEM;break;}r=read_exact(fd,data,size);data[size]=0;consumed+=size;
        if(!r&&size%512){size_t n=512-size%512;r=read_exact(fd,pad,n);if(!r&&!zeroes(pad,n))r=-EINVAL;consumed+=n;}
        if(!r&&!doc){
            if(strcmp(name,"manifest.json")||size>256*1024)r=-EINVAL;
            else{doc=auto_json_parse((char *)data,size);const struct auto_json *version=auto_json_get(doc,"version");files=auto_json_get(doc,"files");
                if(!doc||doc->type!=AJ_OBJECT||doc->count!=3||!jtext(doc,"format")||strcmp(jtext(doc,"format"),format)||!version||version->type!=AJ_NUMBER||version->number!=1||!files||files->type!=AJ_ARRAY||files->count>SUPPORT_COUNT_LIMIT)r=-EINVAL;}
        }else if(!r){
            if(!files||entry>=files->count)r=-EINVAL;
            else{const struct auto_json *item=files->items[entry],*bytes=auto_json_get(item,"bytes");const char *p=jtext(item,"path"),*hash=jtext(item,"sha256");char actual[65];sha256_hex(data,size,actual);
                if(!item||item->type!=AJ_OBJECT||item->count!=3||!p||strcmp(p,name)||!bytes||bytes->type!=AJ_NUMBER||bytes->number!=(double)size||!hash||strcmp(hash,actual))r=-EINVAL;
                else r=support_archive_add(a,name,data,size);
                entry++;
            }
        }
        free(data);if(r<0)break;
    }
    if(!finished&&!r)r=-EINVAL;
    auto_json_free(doc);
    if(!r&&a->count>1)qsort(a->files,a->count,sizeof(*a->files),compare);
done:close(fd);if(r<0)support_archive_free(a);return r;
}
static int sync_tree(int fd){
    int copy=dup(fd);if(copy<0)return -errno;DIR *dir=fdopendir(copy);if(!dir){close(copy);return -errno;}struct dirent *entry;int r=0;
    while((entry=readdir(dir))){if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;struct stat st;if(fstatat(fd,entry->d_name,&st,AT_SYMLINK_NOFOLLOW)<0){r=-errno;break;}
        if(S_ISDIR(st.st_mode)){int next=openat(fd,entry->d_name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(next<0){r=-errno;break;}r=sync_tree(next);close(next);if(r<0)break;}}
    closedir(dir);if(!r&&fsync(fd)<0)r=-errno;return r;
}
int support_archive_extract(const struct support_archive *a,const char *directory){
    int base=open(directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(base<0)return -errno;int r=0;
    for(unsigned i=0;i<a->count&&!r;i++){
        char *path=strdup(a->files[i].path);if(!path){r=-ENOMEM;break;}char *leaf=path;int dir=dup(base);if(dir<0){free(path);r=-errno;break;}
        for(char *slash;(slash=strchr(leaf,'/'));leaf=slash+1){*slash=0;if(mkdirat(dir,leaf,0700)<0&&errno!=EEXIST){r=-errno;break;}int next=openat(dir,leaf,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(next<0){r=-errno;break;}close(dir);dir=next;}
        if(!r){int fd=openat(dir,leaf,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);if(fd<0)r=-errno;else{r=write_exact(fd,a->files[i].data,a->files[i].size);if(!r&&fsync(fd)<0)r=-errno;if(close(fd)<0&&!r)r=-errno;}}
        if(!r&&fsync(dir)<0)r=-errno;
        close(dir);free(path);
    }
    if(!r)r=sync_tree(base);
    close(base);return r;
}
int support_remove_tree(const char *path){
    int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return errno==ENOENT?0:-errno;DIR *dir=fdopendir(fd);if(!dir){close(fd);return -errno;}int r=0;struct dirent *entry;
    while((entry=readdir(dir))){if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;struct stat st;if(fstatat(fd,entry->d_name,&st,AT_SYMLINK_NOFOLLOW)<0){r=-errno;break;}
        if(S_ISDIR(st.st_mode)){char *child=NULL;if(asprintf(&child,"%s/%s",path,entry->d_name)<0){r=-ENOMEM;break;}r=support_remove_tree(child);free(child);}
        else if(unlinkat(fd,entry->d_name,0)<0)r=-errno;
        if(r<0)break;
    }
    closedir(dir);if(!r&&rmdir(path)<0)r=-errno;return r;
}
