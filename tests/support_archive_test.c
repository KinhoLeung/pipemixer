#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sha256.h"
#include "support-archive.h"
int main(void){
    char hash[65];sha256_hex("",0,hash);assert(!strcmp(hash,"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    sha256_hex("abc",3,hash);assert(!strcmp(hash,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    struct sha256 s;sha256_init(&s);char chunk[1000];memset(chunk,'a',sizeof(chunk));for(unsigned i=0;i<1000;i++)sha256_update(&s,chunk,sizeof(chunk));sha256_finish(&s,hash);
    assert(!strcmp(hash,"cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    char root[]="/tmp/pipemixer-archive-XXXXXX";assert(mkdtemp(root));char file[256],directory[256],link[256];snprintf(file,sizeof(file),"%s/config.tar",root);snprintf(directory,sizeof(directory),"%s/extracted",root);snprintf(link,sizeof(link),"%s/extracted/link",root);
    struct support_archive a={0},b={0},c={0};unsigned char binary[]={0,1,255,0,2};
    assert(support_archive_add(&a,"config/labels/场景备注.txt","会议室",strlen("会议室"))==0);
    assert(support_archive_add(&a,"config/data.bin",binary,sizeof(binary))==0);
    assert(support_archive_add(&a,"config/data.bin",binary,1)==-EEXIST);
    assert(support_archive_add(&a,"../escape",binary,1)<0);assert(support_archive_add(&a,"/absolute",binary,1)<0);
    assert(support_archive_add(&a,"config/../escape",binary,1)<0);assert(support_archive_add(&a,"config/huge",binary,SUPPORT_FILE_LIMIT+1)<0);
    assert(support_archive_write(&a,"pipemixer.config",file)==0);assert(support_archive_write(&a,"pipemixer.config",file)==-EEXIST);
    struct stat st;assert(stat(file,&st)==0&&(st.st_mode&0777)==0600);
    assert(support_archive_read(&b,"pipemixer.config",file)==0);assert(b.count==2&&b.total==a.total);char other[65];support_archive_digest(&a,hash);support_archive_digest(&b,other);assert(!strcmp(hash,other));
    assert(support_archive_read(&c,"pipemixer.diagnostics",file)<0);assert(mkdir(directory,0700)==0);assert(support_archive_extract(&b,directory)==0);
    assert(symlink("/etc/passwd",link)==0);assert(support_archive_capture(&c,directory)<0);support_archive_free(&c);assert(unlink(link)==0);
    assert(support_archive_capture(&c,directory)==0);support_archive_digest(&c,other);assert(!strcmp(hash,other));support_archive_free(&c);
    int fd=open(file,O_RDWR);assert(fd>=0);assert(lseek(fd,1536,SEEK_SET)==1536);unsigned char byte;assert(read(fd,&byte,1)==1);byte^=1;assert(lseek(fd,1536,SEEK_SET)==1536);assert(write(fd,&byte,1)==1);close(fd);
    assert(support_archive_read(&c,"pipemixer.config",file)<0);assert(c.count==0);
    support_archive_free(&a);support_archive_free(&b);assert(support_remove_tree(root)==0);
    puts("PASS NIST SHA-256 vectors, checksummed tar round-trip, UTF-8/binary files, size/path/link rejection and no-overwrite output");return 0;
}
