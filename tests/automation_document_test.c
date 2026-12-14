#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "automation-config.h"
#include "automation-document.h"

/* This test has no audio session; decoded conditions have no runtime meters. */
struct peak_meter;
void peak_meter_destroy(struct peak_meter *meter) { assert(!meter); }
bool managed_valid_name(const char *name) {
    if(!name||!*name||strlen(name)>48) return false;
    for(const char *p=name;*p;p++) if(!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-",*p)) return false;
    return true;
}
char *scene_directory(void) { char *path=NULL; assert(asprintf(&path,"%s/pipemixer/scenes",getenv("XDG_CONFIG_HOME"))>0); return path; }
static char *read_file(const char *path) {
    FILE *stream=fopen(path,"r"); assert(stream); assert(fseek(stream,0,SEEK_END)==0); long length=ftell(stream); rewind(stream);
    char *text=calloc(length+1,1); assert(text); assert(fread(text,1,length,stream)==(size_t)length); assert(fclose(stream)==0); return text;
}
int main(void) {
    char root[]="/tmp/pipemixer-auto-document-XXXXXX"; assert(mkdtemp(root)); assert(setenv("XDG_CONFIG_HOME",root,1)==0);
    char error[256]={0}; struct automation_document *doc=NULL,*other=NULL;
    assert(automation_document_open(&doc,error,sizeof(error))==0); assert(!doc->existed);
    assert(access(doc->path,F_OK)<0); assert(automation_document_save(doc,error,sizeof(error))==0);
    struct stat st; assert(stat(doc->path,&st)==0&&(st.st_mode&0777)==0600);
    automation_document_free(doc); doc=NULL;
    assert(automation_config_import("assets/automation/example.json",error,sizeof(error))==0);
    assert(automation_document_open(&doc,error,sizeof(error))==0);
    assert(automation_document_open(&other,error,sizeof(error))==0);
    struct auto_json *rules=auto_json_get(doc->root,"rules"); assert(rules->count==3);
    assert(auto_json_set(rules->items[0],"priority",auto_json_number(200))==0);
    assert(auto_json_set(rules->items[1],"enabled",auto_json_boolean(true))==0);
    assert(automation_document_validate(doc,error,sizeof(error))==0);
    assert(automation_document_save(doc,error,sizeof(error))==0);
    char *saved=read_file(doc->path); error[0]=0;
    assert(automation_document_save(other,error,sizeof(error))==-ESTALE);
    char *after=read_file(doc->path); assert(!strcmp(saved,after)); free(after);
    automation_document_free(other); other=NULL;
    assert(automation_document_open(&other,error,sizeof(error))==0);
    assert(automation_config_enable("voice_duck",true,error,sizeof(error))==0);
    error[0]=0; assert(automation_document_save(other,error,sizeof(error))==-ESTALE);
    automation_document_free(other); other=NULL;
    automation_document_free(doc); doc=NULL;
    assert(automation_document_open(&doc,error,sizeof(error))==0);
    rules=auto_json_get(doc->root,"rules");
    struct auto_json *clone=auto_json_clone(rules->items[0]); assert(clone);
    assert(auto_json_set(clone,"name",auto_json_string("copy1"))==0); assert(auto_json_append(rules,clone)==0);
    assert(automation_document_validate(doc,error,sizeof(error))==0);
    assert(auto_json_set(clone,"name",auto_json_string("voice_duck"))==0);
    error[0]=0; assert(automation_document_save(doc,error,sizeof(error))==-EINVAL);
    auto_json_delete(rules,rules->count-1);
    struct auto_json *actions=auto_json_get(rules->items[0],"actions"),*value=auto_json_get(actions->items[0],"value");
    double old=value->number; value->number=NAN; error[0]=0;
    assert(automation_document_validate(doc,error,sizeof(error))==-EINVAL); value->number=old;
    struct auto_json *condition=auto_json_new(AJ_OBJECT);
    assert(auto_json_set(condition,"elapsed_ms",auto_json_number(0))==0);
    for(unsigned i=0;i<8;i++) {
        struct auto_json *parent=auto_json_new(AJ_OBJECT),*array=auto_json_new(AJ_ARRAY);
        assert(auto_json_append(array,condition)==0); assert(auto_json_set(parent,"all",array)==0); condition=parent;
    }
    assert(auto_json_set(rules->items[0],"when",condition)==0);
    assert(automation_document_save(doc,error,sizeof(error))==0);
    struct auto_config *config=NULL; assert(automation_config_load(doc->path,&config,error,sizeof(error))==0); automation_config_free(config);
    assert(automation_document_open(&other,error,sizeof(error))==0);
    char lockfile[512]; snprintf(lockfile,sizeof(lockfile),"%s.lock",doc->path);
    int lock=open(lockfile,O_RDWR); assert(lock>=0&&flock(lock,LOCK_EX|LOCK_NB)==0);
    error[0]=0; assert(automation_document_save(other,error,sizeof(error))==-EBUSY); close(lock);
    assert(unlink(doc->path)==0); error[0]=0; assert(automation_document_save(other,error,sizeof(error))==-ESTALE);
    automation_document_free(other); automation_document_free(doc); free(saved);
    assert(unlink(lockfile)==0); char app[512]; snprintf(app,sizeof(app),"%s/pipemixer",root); assert(rmdir(app)==0);
    snprintf(lockfile,sizeof(lockfile),"%s/.pipemixer-config.lock",root);assert(unlink(lockfile)==0);assert(rmdir(root)==0);
    puts("AUTOMATION DOCUMENT: roundtrip, depth, atomic save, permission, validation, CLI conflict and lock protection passed");
}
