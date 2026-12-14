#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "i18n.h"
#include "tui/tui.h"
#include "tui/help.h"
#include "tui/input.h"
#include "tui/maintenance-ui.h"
#include "automation-document.h"

enum view { CLOSED, HOME, PREVIEW };
static enum view view;
static pid_t worker;
static int output_fd=-1,error_fd=-1;
static bool quit_pending;
static char operation[32],file[4096],last_path[4096],last_backup[4096];
static char *output;
static size_t output_size,error_size;
static char errors[8192],progress_line[256];
static struct auto_json *preview;

bool maintenance_ui_active(void){return view!=CLOSED;}
void maintenance_ui_cancel(void){view=CLOSED;auto_json_free(preview);preview=NULL;}
void maintenance_ui_cleanup(void){maintenance_ui_cancel();free(output);output=NULL;if(output_fd>=0)close(output_fd);if(error_fd>=0)close(error_fd);output_fd=error_fd=-1;}
bool maintenance_ui_quit(void){if(!worker)return false;quit_pending=true;tui_notice_progress(tr("Completing the maintenance operation before exit..."));return true;}
static const char *text(const struct auto_json *j,const char *key){const struct auto_json *v=auto_json_get(j,key);return v&&v->type==AJ_STRING?v->text:NULL;}
static unsigned number(const struct auto_json *j,const char *key){const struct auto_json *v=auto_json_get(j,key);return v&&v->type==AJ_NUMBER?v->number:0;}
static void choose(struct tui_menu *menu,struct tui_menu_item *pick);
static void install(enum view next,unsigned count){
    if(tui.menu)tui_menu_free(tui.menu);
    view=next;tui.menu=tui_menu_create(count);tui.menu->callback=choose;tui.menu_active=true;tui_menu_resize(tui.menu,tui.term_width,tui.term_height);
    for(unsigned i=0;i<count;i++)tui.menu->items[i].data.uint=i;
}
void maintenance_ui_refresh(void){if(view==CLOSED||!tui.menu)return;
    struct tui_menu *m=tui.menu;wstring_clear(&m->header);wstring_clear(&m->details);tui_menu_controls(m,"action",NULL);
    wstring_appendsz(&m->header,tr(view==HOME?"Configuration and maintenance":"Configuration import preview"));
    if(view==HOME){
        const char *rows[]={"Export all configuration","Import configuration (preview first)","Create diagnostic package","Last package","Previous configuration backup"};
        for(unsigned i=0;i<m->n_items;i++){wstring_clear(&m->items[i].wstr);wstring_appendsz(&m->items[i].wstr,tr(rows[i]));if(i>=3)wstring_printf(&m->items[i].wstr,L": %s",i==3?(*last_path?last_path:tr("none")):(*last_backup?last_backup:tr("none")));}
        wstring_appendsz(&m->details,tr("Exports include all files in the application configuration directory except locks and temporary files. Recordings are separate. Import validates everything before replacement and keeps the previous directory. Restart the TUI to apply imported key bindings and layout settings."));
        if(*last_path)wstring_printf(&m->details,L"\n%s",last_path);
        if(*last_backup)wstring_printf(&m->details,L"\n%s",last_backup);
    }else{
        const struct auto_json *changes=auto_json_get(preview,"changes");
        for(unsigned i=0;i<m->n_items;i++){struct wstring *w=&m->items[i].wstr;wstring_clear(w);
            if(!i)wstring_appendsz(w,tr("Apply replacement and keep automatic backup"));
            else if(i==1)wstring_appendsz(w,tr("Cancel import"));
            else if(i==2)wstring_printf(w,trw(L"Add %u | replace %u | remove %u | unchanged %u"),number(preview,"added"),number(preview,"replaced"),number(preview,"removed"),number(preview,"unchanged"));
            else if(changes&&i-3<changes->count){const struct auto_json *change=changes->items[i-3];wstring_printf(w,L"%s: %s",tr(text(change,"action")?:""),text(change,"path")?:"");}
        }
        wstring_printf(&m->details,L"%s\n%s",file,tr("Import replaces the configuration directory, including removal of files absent from this package. Changes after this preview require a new preview. Saved scenes are not loaded by this operation."));
    }
    tui_menu_resize(m,tui.term_width,tui.term_height);
}
static int start(const char *command){
    if(worker)return -EBUSY;
    free(output);output=calloc(512*1024+1,1);if(!output)return -ENOMEM;
    int out[2],err[2];if(pipe2(out,O_CLOEXEC|O_NONBLOCK)<0)return -errno;
    if(pipe2(err,O_CLOEXEC|O_NONBLOCK)<0){int r=-errno;close(out[0]);close(out[1]);return r;}
    const char *expect=preview?text(preview,"token"):NULL;bool importing=!strcmp(command,"import-config");
    if(importing&&!expect){close(out[0]);close(out[1]);close(err[0]);close(err[1]);return -ESTALE;}
    char *args[]={"pipemixer","--json",(char *)command,(!strcmp(command,"preview-config-import")||importing)?file:NULL,importing?"--replace":NULL,importing?"--expect":NULL,importing?(char *)expect:NULL,NULL};
    pid_t pid=fork();if(pid<0){int r=-errno;close(out[0]);close(out[1]);close(err[0]);close(err[1]);return r;}
    if(!pid){close(out[0]);close(err[0]);fcntl(out[1],F_SETFL,fcntl(out[1],F_GETFL)&~O_NONBLOCK);fcntl(err[1],F_SETFL,fcntl(err[1],F_GETFL)&~O_NONBLOCK);
        dup2(out[1],STDOUT_FILENO);dup2(err[1],STDERR_FILENO);close(out[1]);close(err[1]);int fd=open("/dev/null",O_RDONLY);if(fd>=0){dup2(fd,STDIN_FILENO);close(fd);}setenv("PIPEMIXER_MAINTENANCE_PROGRESS","1",1);execv("/proc/self/exe",args);_exit(127);}
    close(out[1]);close(err[1]);worker=pid;output_fd=out[0];error_fd=err[0];output_size=error_size=0;errors[0]=progress_line[0]=0;snprintf(operation,sizeof(operation),"%s",command);
    tui_notice_progress(tr(!strcmp(command,"diagnostic-package")?"Collecting diagnostic package...":importing?"Importing configuration...":!strcmp(command,"export-config")?"Exporting configuration...":"Validating configuration package..."));return 0;
}
static int select_file(const char *value){if(!*value||strlen(value)>=sizeof(file))return -EINVAL;snprintf(file,sizeof(file),"%s",value);return start("preview-config-import");}
static void choose(struct tui_menu *menu,struct tui_menu_item *pick){
    if(worker){tui_notice_progress(tr("Maintenance operation in progress"));return;}
    unsigned i=pick->data.uint;int r=0;
    if(view==HOME){if(i==0)r=start("export-config");else if(i==1){tui_input_open("Configuration package path",file,sizeof(file)-1,select_file,NULL);tui_input_success_notice(NULL);}else if(i==2)r=start("diagnostic-package");}
    else if(view==PREVIEW){if(i==0)r=start("import-config");else if(i==1){auto_json_free(preview);preview=NULL;install(HOME,5);maintenance_ui_refresh();}}
    if(r<0)tui_notice_error(strerror(-r));
}
static void drain(int fd,char *buffer,size_t *used,size_t capacity){char chunk[4096];ssize_t n;while((n=read(fd,chunk,sizeof(chunk)))>0){size_t bytes=n;if(bytes>capacity-1-*used)bytes=capacity-1-*used;memcpy(buffer+*used,chunk,bytes);*used+=bytes;buffer[*used]=0;}}
bool maintenance_ui_poll(void){
    if(!worker)return false;
    drain(output_fd,output,&output_size,512*1024+1);drain(error_fd,errors,&error_size,sizeof(errors));
    const char *line=errors,*latest=NULL;while((line=strstr(line,"PROGRESS "))){const char *end=strchr(line,'\n');if(!end)break;latest=line+9;line=end+1;}
    if(latest){size_t n=strcspn(latest,"\n");if(n<sizeof(progress_line)&&(strlen(progress_line)!=n||strncmp(progress_line,latest,n))){memcpy(progress_line,latest,n);progress_line[n]=0;char message[384];snprintf(message,sizeof(message),tr("Maintenance: %s"),tr(progress_line));tui_notice_progress(message);}}
    int status;pid_t done=waitpid(worker,&status,WNOHANG);if(done<=0)return false;
    drain(output_fd,output,&output_size,512*1024+1);drain(error_fd,errors,&error_size,sizeof(errors));close(output_fd);close(error_fd);output_fd=error_fd=-1;worker=0;
    if(!WIFEXITED(status)||WEXITSTATUS(status)){
        const char *reason=strstr(errors,"pipemixer:");tui_notice_error(reason?:tr("Maintenance operation failed"));
    }else{
        struct auto_json *reply=auto_json_parse(output,output_size);
        if(!reply)tui_notice_error(tr("Cannot read maintenance result"));
        else if(!strcmp(operation,"preview-config-import")){
            if(view!=CLOSED){auto_json_free(preview);preview=reply;reply=NULL;const struct auto_json *changes=auto_json_get(preview,"changes");install(PREVIEW,3+(changes?changes->count:0));tui.menu->selected=1;maintenance_ui_refresh();}
            tui_notice(tr("Configuration package validated; review changes before applying"));
        }else{const char *path=text(reply,"path"),*backup=text(reply,"backup");if(path)snprintf(last_path,sizeof(last_path),"%s",path);if(backup)snprintf(last_backup,sizeof(last_backup),"%s",backup);
            char message[4608];snprintf(message,sizeof(message),tr(!strcmp(operation,"import-config")?"Configuration imported; previous directory: %s":"Package saved: %s"),!strcmp(operation,"import-config")?(backup?:tr("none")):(path?:""));tui_notice(message);
            if(view!=CLOSED){auto_json_free(preview);preview=NULL;install(HOME,5);maintenance_ui_refresh();}
        }
        auto_json_free(reply);
    }
    free(output);output=NULL;if(quit_pending){quit_pending=false;tui_bind_quit((union tui_bind_data){0});}return true;
}
bool maintenance_ui_key(wint_t key){if(view!=CLOSED&&worker&&(key=='\n'||key=='\r'||key==' ')){tui_notice_progress(tr("Maintenance operation in progress"));return true;}return false;}
void tui_bind_manage_maintenance(union tui_bind_data data){tui_bind_cancel_selection((union tui_bind_data){0});install(HOME,5);maintenance_ui_refresh();}
