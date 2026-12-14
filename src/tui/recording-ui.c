#define _GNU_SOURCE
#include "i18n.h"
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <spa/utils/json.h>
#include "tui/tui.h"
#include "tui/help.h"
#include "tui/recording-ui.h"
#include "tui/routing.h"
#include "tui/input.h"
#include "tui/number.h"
#include "config.h"
#include "recorder.h"
#include "recording-session.h"
#include "playback.h"
#include "labels.h"
#include "pw/common.h"
#include "diagnostics.h"
#include "pw/graph.h"
#include "utils.h"

enum view { CLOSED, LIST, CREATE, DETAIL, STOP, LIBRARY, TAKE, OUTPUT };
static enum view view;
static char selected[49],sessions[16][49],nodes[256][512];
static bool marked[256];
static unsigned n_sessions,n_nodes;
static struct capture_child starting={.ready_fd=-1};
static bool starting_pending,quit_pending;
static uint64_t deadline,last_poll;
static pid_t command_pid;
static int error_fd=-1;
static char command_error[256],command_path[4096];
static size_t error_size;
static bool recording;
static unsigned history_seconds;
static char library_root[4096];
static struct recorded_entry *takes;
static unsigned n_takes;
static struct recorded_session take;
static bool refresh_library;
static char output[512],outputs[256][512];
static unsigned n_outputs,number_pid;
static bool have_player,command_playback;
static struct playback_status player;
static double loop_a,loop_b;

void recording_ui_cancel(void){view=CLOSED;}
bool recording_ui_quit(void){if(!command_pid)return false;quit_pending=true;tui_notice_progress(tr(command_playback?"Completing the playback operation before exit...":"Completing the recording operation before exit..."));return true;}
void recording_ui_cleanup(void){recording_ui_cancel();if(starting_pending)capture_child_cancel(&starting);starting_pending=false;if(error_fd>=0)close(error_fd);error_fd=-1;recorded_sessions_free(takes,n_takes);takes=NULL;n_takes=0;}
static bool pending(void){return starting_pending||command_pid;}
static void install(enum view next,unsigned count,tui_menu_callback_t callback){if(tui.menu)tui_bind_cancel_selection((union tui_bind_data){0});view=next;tui.menu=tui_menu_create(count);tui.menu->callback=callback;tui_menu_controls(tui.menu,next==CREATE?"toggle":next==LIST?"open":"action",next==CREATE?"Space: toggle":NULL);tui.menu_active=true;tui_menu_resize(tui.menu,tui.term_width,tui.term_height);last_poll=0;}
static void open_list(void);
static void open_detail(void);
static void update(void);
bool recording_ui_active(void){return view!=CLOSED;}
void recording_ui_refresh(void){if(view!=CLOSED){tui_menu_controls(tui.menu,view==CREATE?"toggle":view==LIST||view==LIBRARY?"open":"action",view==CREATE?"Space: toggle":view==TAKE?"Space: play/pause":NULL);update();}}
static void open_library(void);
static void open_take(const char *directory);
static void run_audio_command(const char *command,const char *first,const char *second,const char *third);
static bool current_player(void){return have_player&&!strcmp(player.directory,take.directory);}
static const char *node_title(const char *name){
    uint32_t id;if(graph_resolve_node(name,&id)<0)return name;
    const struct graph_node *node=graph_node_find(id);if(!node)return name;
    const char *alias=labels_node_display(&node->props),*description=dict_get(&node->props,PW_KEY_NODE_DESCRIPTION);
    return alias?:description?:name;
}
static void poll_player(void){have_player=playback_request(&(struct playback_request){.operation=PLAYBACK_STATUS},&player,12)==0;}
static int control(const struct playback_request *request){
    poll_player();if(!current_player())return -ESTALE;
    struct playback_status reply;int r=playback_request(request,&reply,25);
    if(r<0)tui_notice_error(*reply.error?reply.error:strerror(-r));else player=reply;
    return r;
}
static int apply_position(double value){poll_player();if(!current_player()||player.pid!=number_pid)return -ESTALE;return control(&(struct playback_request){.operation=PLAYBACK_SEEK,.seconds=value});}
static int apply_loop_start(double value){
    if(value>=loop_b)return -ERANGE;
    poll_player();
    if((number_pid&&!current_player())||(current_player()&&player.pid!=number_pid))return -ESTALE;
    if(current_player()&&player.loop){int r=control(&(struct playback_request){.operation=PLAYBACK_LOOP,.enabled=true,.seconds=value,.end_seconds=loop_b});if(r<0)return r;}
    loop_a=value;return 0;
}
static int apply_loop_end(double value){
    if(value<=loop_a)return -ERANGE;
    poll_player();
    if((number_pid&&!current_player())||(current_player()&&player.pid!=number_pid))return -ESTALE;
    if(current_player()&&player.loop){int r=control(&(struct playback_request){.operation=PLAYBACK_LOOP,.enabled=true,.seconds=loop_a,.end_seconds=value});if(r<0)return r;}
    loop_b=value;return 0;
}
static int change_library_root(const char *text){
    if(!*text)return -EINVAL;
    DIR *dir=opendir(text);if(!dir)return -errno;closedir(dir);
    char *path=realpath(text,NULL);if(!path)return -errno;
    if(strlen(path)>=sizeof(library_root)){free(path);return -ENAMETOOLONG;}
    strcpy(library_root,path);free(path);refresh_library=true;return 0;
}
static void choose_output(struct tui_menu *menu,struct tui_menu_item *pick){unsigned i=pick->data.uint;if(i&&i<=n_outputs)snprintf(output,sizeof(output),"%s",outputs[i-1]);open_take(take.directory);}
static void output_node(const struct graph_node *node,void *data){
    const char *cls=dict_get(&node->props,PW_KEY_MEDIA_CLASS),*name=graph_node_name(node->id);
    if(n_outputs<256&&name&&strlen(name)<512&&cls&&(!strcmp(cls,"Audio/Sink")||!strcmp(cls,"Audio/Duplex"))&&graph_node_has_ports(node->id,PW_DIRECTION_INPUT))snprintf(outputs[n_outputs++],512,"%s",name);
}
static void choose_take(struct tui_menu *menu,struct tui_menu_item *pick){
    if(pending())return;
    unsigned action=pick->data.uint;poll_player();bool current=current_player();
    if(!take.frames&&(action==0||(action>=3&&action<=6))){tui_notice_error(tr("Recording contains no audio"));return;}
    if(action==0){
        if(current){if(*player.error){tui_notice_error(player.error);return;}control(&(struct playback_request){.operation=PLAYBACK_PAUSE,.enabled=!player.paused&&!player.ended});}
        else if(have_player)tui_notice_error(tr("Stop the current playback before opening another recording"));
        else{command_path[0]=0;run_audio_command("play-recording",take.directory,*output?output:NULL,NULL);}
    }else if(action==1){if(!have_player){tui_notice(tr("No recording is open for playback"));return;}command_path[0]=0;run_audio_command("stop-playback",NULL,NULL,NULL);}
    else if(action==2){
        if(current){tui_notice_error(tr("Stop playback before changing output"));return;}
        n_outputs=0;graph_foreach_node(output_node,NULL);install(OUTPUT,n_outputs+1,choose_output);update();
    }else if(action==3){
        if(!current){tui_notice_error(tr("Start playback before seeking"));return;}
        number_pid=player.pid;tui_number_open("Playback position","s",player.position/(double)player.rate,
            player.loop?loop_a:0,player.loop?loop_b-1.0/player.rate:take.frames/(double)take.rate,false,apply_position);
    }else if(action==4){
        if(!current){tui_notice_error(tr("Start playback before enabling a loop"));return;}
        control(&(struct playback_request){.operation=PLAYBACK_LOOP,.enabled=!player.loop,.seconds=loop_a,.end_seconds=loop_b});
    }else if(action==5||action==6){
        number_pid=current?player.pid:0;
        tui_number_open(action==5?"Loop start":"Loop end","s",action==5?loop_a:loop_b,
            action==5?0:loop_a+1.0/take.rate,action==5?loop_b-1.0/take.rate:take.frames/(double)take.rate,false,action==5?apply_loop_start:apply_loop_end);
    }else if(action==7)open_library();
    else if(action>=12&&action<12+take.count){
        if(!current){tui_notice_error(tr("Start playback before muting tracks"));return;}
        unsigned track=action-12;control(&(struct playback_request){.operation=PLAYBACK_MUTE,.track=track+1,.enabled=!(player.mute_mask&(1u<<track))});
    }
    if(view==TAKE)update();
}
static void open_take(const char *directory){
    struct recorded_session next;int r=recorded_session_load(directory,&next);
    if(r<0){tui_notice_error(tr("Cannot read recording session metadata"));return;}
    if(strcmp(take.directory,next.directory)){loop_a=0;loop_b=next.frames/(double)next.rate;}
    take=next;poll_player();if(current_player())snprintf(output,sizeof(output),"%s",player.target);
    else if(!*output)snprintf(output,sizeof(output),"%s",pipewire_get_default(DEFAULT_AUDIO_SINK)?:"");
    install(TAKE,12+take.count,choose_take);tui_menu_controls(tui.menu,"action","Space: play/pause");update();
}
static void choose_library(struct tui_menu *menu,struct tui_menu_item *pick){unsigned i=pick->data.uint;
    if(i==0)open_library();
    else if(i==1)tui_input_open("Recording library directory",library_root,sizeof(library_root)-1,change_library_root,NULL);
    else if(i==2){poll_player();if(have_player)open_take(player.directory);else tui_notice(tr("No recording is open for playback"));}
    else if(i==3){poll_player();if(!have_player){tui_notice(tr("No recording is open for playback"));return;}command_path[0]=0;run_audio_command("stop-playback",NULL,NULL,NULL);}
    else if(i-4<n_takes)open_take(takes[i-4].directory);
}
static void open_library(void){
    if(!*library_root){char *base=capture_default_directory();if(!base)return;snprintf(library_root,sizeof(library_root),"%s",base);free(base);}
    struct recorded_entry *next;unsigned count;int r=recorded_sessions_list(library_root,&next,&count);
    if(r<0){tui_notice_error(strerror(-r));return;}
    recorded_sessions_free(takes,n_takes);takes=next;n_takes=count;
    install(LIBRARY,n_takes+4,choose_library);update();
}
static int mkdirs(char *path){for(char *p=path+1;*p;p++)if(*p=='/'){*p=0;if(mkdir(path,0700)<0&&errno!=EEXIST){*p='/';return -errno;}*p='/';}return mkdir(path,0700)<0&&errno!=EEXIST?-errno:0;}
static bool new_take(void){char *base=capture_default_directory();if(!base)return false;int r=mkdirs(base);if(r<0){tui_notice_error(strerror(-r));free(base);return false;}time_t now=time(NULL);struct tm tm;localtime_r(&now,&tm);char stamp[32];strftime(stamp,sizeof(stamp),"%Y%m%d-%H%M%S",&tm);int length=snprintf(command_path,sizeof(command_path),"%s/take-%s-%09u",base,stamp,(unsigned)(diagnostics_now_ns()%1000000000));free(base);if(length>=(int)sizeof(command_path)){tui_notice_error(tr("Recording path is too long"));return false;}return true;}
/* Export and file finalization run in another process; the menu keeps responding. */
static void run_audio_command(const char *command,const char *first,const char *second,const char *third){if(pending())return;
    int fds[2];if(pipe2(fds,O_CLOEXEC|O_NONBLOCK)<0){tui_notice_error(strerror(errno));return;}
    char *args[]={"pipemixer","--timeout","30000",(char*)command,(char*)first,(char*)second,(char*)third,NULL};
    pid_t pid=fork();if(pid<0){close(fds[0]);close(fds[1]);tui_notice_error(strerror(errno));return;}
    if(!pid){close(fds[0]);dup2(fds[1],STDERR_FILENO);close(fds[1]);int fd=open("/dev/null",O_RDWR);dup2(fd,STDIN_FILENO);dup2(fd,STDOUT_FILENO);close(fd);execv("/proc/self/exe",args);_exit(127);}
    close(fds[1]);command_pid=pid;error_fd=fds[0];error_size=0;command_error[0]=0;command_playback=!strcmp(command,"play-recording")||!strcmp(command,"stop-playback");
    tui_notice_progress(tr(command_playback?"Playback command: waiting for worker":!strcmp(command,"export-history")?"Exporting audio: writing WAV tracks":!strcmp(command,"stop-recording")?"Stopping recording: finalizing WAV tracks":"Recording command: waiting for worker"));
}
static void run_command(const char *command,const char *directory,const char *seconds){run_audio_command(command,selected,directory,seconds);}
static void choose_stop(struct tui_menu *menu,struct tui_menu_item *pick){if(pending())return;if(pick->data.uint==1)run_command("stop-history",NULL,NULL);open_detail();}
static void choose_detail(struct tui_menu *menu,struct tui_menu_item *pick){if(pending())return;unsigned action=pick->data.uint;
    if(action==0||action==1){if(recording){tui_notice_error(tr("Stop continuous recording before exporting the cache"));return;}char seconds[16];snprintf(seconds,sizeof(seconds),"%u",history_seconds>=5?5:history_seconds?:1);if(new_take())run_command("export-history",command_path,action==0?seconds:NULL);}
    else if(action==2){if(recording){command_path[0]=0;run_command("stop-recording",NULL,NULL);}else if(new_take())run_command("record-history",command_path,NULL);}
    else if(action==3){install(STOP,2,choose_stop);wstring_printf(&tui.menu->header,trw(L"Stop cache %s and finalize any recording?"),selected);wstring_printf(&tui.menu->items[0].wstr,trw(L"Cancel"));wstring_printf(&tui.menu->items[1].wstr,trw(L"Stop cache"));tui.menu->items[0].data.uint=0;tui.menu->items[1].data.uint=1;}
    else if(action==4)open_list();
}
static void source_node(const struct graph_node *node,void *data){if(n_nodes==256||!graph_node_is_audio(node)||!graph_node_has_ports(node->id,PW_DIRECTION_OUTPUT))return;const char *name=graph_node_name(node->id);if(name&&strlen(name)<512)snprintf(nodes[n_nodes++],512,"%s",name);}
static void choose_create(struct tui_menu *menu,struct tui_menu_item *pick){if(pending())return;unsigned index=pick->data.uint;
    if(index>=2){marked[index-2]=!marked[index-2];update();return;}
    const char *sources[CAPTURE_TRACK_LIMIT];unsigned count=0;for(unsigned i=0;i<n_nodes;i++)if(marked[i]){if(count==CAPTURE_TRACK_LIMIT){tui_notice_error(tr("Select at most 8 stereo tracks"));return;}sources[count++]=nodes[i];}
    if(!count){tui_notice_error(tr("Select at least one source"));return;}
    for(unsigned n=1;;n++){bool used=false;snprintf(selected,sizeof(selected),"history%u",n);for(unsigned i=0;i<n_sessions;i++)if(!strcmp(selected,sessions[i]))used=true;if(!used)break;}
    char error[256]={0};int result=capture_spawn(selected,index?30:10,sources,count,&starting,error,sizeof(error));if(result<0){tui_notice_error(error[0]?error:strerror(-result));return;}
    starting_pending=true;deadline=diagnostics_now_ns()+10000000000ull;open_detail();tui_notice_progress(tr("Starting audio history: waiting for sources"));
}
static void open_create(void){n_nodes=0;memset(marked,0,sizeof(marked));graph_foreach_node(source_node,NULL);
    uint32_t focus=tui.routing_active?routing_selected_node(false):PW_ID_ANY;struct tui_tab_item *item=tui.tabs[tui.tab_index].focused;if(!tui.routing_active&&item&&item->type==TUI_TAB_ITEM_TYPE_NODE)focus=item->as.node.id;const char *name=graph_node_name(focus);bool focused_source=false;for(unsigned i=0;i<n_nodes;i++)if(name&&!strcmp(name,nodes[i]))marked[i]=focused_source=true;
    install(CREATE,n_nodes+2,choose_create);if(focused_source)tui_menu_attach_node(tui.menu,focus);update();
}
static void choose_list(struct tui_menu *menu,struct tui_menu_item *pick){if(pending())return;unsigned index=pick->data.uint;if(index==n_sessions){open_create();return;}if(index==n_sessions+1){open_library();return;}if(index<n_sessions){snprintf(selected,sizeof(selected),"%s",sessions[index]);open_detail();}}
static void open_list(void){n_sessions=capture_list(sessions,16);install(LIST,n_sessions+2,choose_list);update();}
static void open_detail(void){install(DETAIL,17,choose_detail);update();}
static double number(struct spa_json *object,const char *key){const char *v;return spa_json_object_find(object,key,&v)>0?strtod(v,NULL):0;}
static void string(struct spa_json *object,const char *key,char *out,unsigned size){const char *v;int len=spa_json_object_find(object,key,&v);out[0]=0;if(len>0)spa_json_parse_stringn(v,len,out,size);}
static void update(void){if(view==CLOSED||!tui.menu)return;struct tui_menu *m=tui.menu;wstring_clear(&m->header);wstring_clear(&m->details);for(unsigned i=0;i<m->n_items;i++){wstring_clear(&m->items[i].wstr);m->items[i].data.uint=i;}
    if(view==STOP){wstring_printf(&m->header,trw(L"Stop cache %s and finalize any recording?"),selected);wstring_printf(&m->items[0].wstr,trw(L"Cancel"));wstring_printf(&m->items[1].wstr,trw(L"Stop cache"));return;}
    if(view==LIST){wstring_printf(&m->header,trw(L"Audio history / multitrack recording"));for(unsigned i=0;i<n_sessions;i++)wstring_printf(&m->items[i].wstr,L"%s",sessions[i]);wstring_printf(&m->items[n_sessions].wstr,trw(L"Create audio history..."));wstring_printf(&m->items[n_sessions+1].wstr,trw(L"Recorded sessions..."));return;}
    if(view==LIBRARY){
        poll_player();
        wstring_printf(&m->header,trw(L"Recorded sessions (%u)"),n_takes);wstring_printf(&m->details,L"%s",library_root);
        wstring_printf(&m->items[0].wstr,trw(L"Refresh recordings"));wstring_printf(&m->items[1].wstr,trw(L"Directory: %s"),library_root);
        wstring_printf(&m->items[2].wstr,trw(L"Current playback: %s"),tr(have_player?*player.error?"error":player.ended?"finished":player.paused?"paused":"playing":"stopped"));
        wstring_printf(&m->items[3].wstr,trw(L"Stop playback"));
        for(unsigned i=0;i<n_takes;i++){struct recorded_entry *e=&takes[i];const char *name=strrchr(e->directory,'/');name=name?name+1:e->directory;
            if(e->result)wstring_printf(&m->items[i+4].wstr,trw(L"[invalid] %s"),name);
            else{struct recorded_session *s=e->session;uint64_t seconds=s->frames/s->rate;
                wstring_printf(&m->items[i+4].wstr,trw(L"[%s] %s | %02u:%02u:%02u | %u tracks"),tr(!s->complete?"unfinished":*s->error?"error":"complete"),name,(unsigned)(seconds/3600),(unsigned)(seconds/60%60),(unsigned)(seconds%60),s->count);}
            if(m->selected==i+4)wstring_printf(&m->details,L"\n%s",e->directory);
        }return;
    }
    if(view==OUTPUT){
        wstring_printf(&m->header,trw(L"Choose playback output"));wstring_printf(&m->items[0].wstr,trw(L"Back to recording"));
        for(unsigned i=0;i<n_outputs;i++)wstring_printf(&m->items[i+1].wstr,L"[%c] %s (%s)",!strcmp(outputs[i],output)?'x':' ',node_title(outputs[i]),outputs[i]);
        if(m->selected&&m->selected<=n_outputs)wstring_printf(&m->details,L"%s",outputs[m->selected-1]);
        return;
    }
    if(view==TAKE){
        poll_player();bool current=current_player();if(current&&player.loop){loop_a=player.loop_start/(double)player.rate;loop_b=player.loop_end/(double)player.rate;}
        const char *name=strrchr(take.directory,'/');wstring_printf(&m->header,trw(L"Recording: %s"),name?name+1:take.directory);
        const char *state=current?*player.error?"error":player.ended?"finished":player.paused?"paused":"playing":take.complete?"stopped":"unfinished";
        wstring_printf(&m->items[0].wstr,L"%s",tr(current?player.ended?"Replay recording":player.paused?"Resume playback":"Pause playback":"Play recording"));
        wstring_printf(&m->items[1].wstr,trw(L"Stop playback"));
        wstring_printf(&m->items[2].wstr,trw(L"Output: %s..."),*output?node_title(output):tr("system default"));
        wstring_printf(&m->items[3].wstr,trw(L"Position: %.3f / %.3f s..."),current?player.position/(double)player.rate:0,take.frames/(double)take.rate);
        wstring_printf(&m->items[4].wstr,trw(L"Loop: %s"),tr(current&&player.loop?"on":"off"));
        wstring_printf(&m->items[5].wstr,trw(L"Loop start: %.6f s..."),loop_a);wstring_printf(&m->items[6].wstr,trw(L"Loop end: %.6f s..."),loop_b);
        wstring_printf(&m->items[7].wstr,trw(L"Back to recorded sessions"));
        wstring_printf(&m->items[8].wstr,trw(L"State: %s"),tr(state));
        wstring_printf(&m->items[9].wstr,trw(L"Duration %.3f s | %u stereo tracks"),take.frames/(double)take.rate,take.count);
        wstring_printf(&m->items[10].wstr,trw(L"%u parts | 48000 Hz | float32"),take.parts);
        const char *error=current&&*player.error?player.error:take.error;
        wstring_printf(&m->items[11].wstr,trw(L"Last error: %s"),*error?tr(error):tr("none"));
        tui_menu_controls(m,"action","Space: play/pause");
        wstring_printf(&m->hint,trw(L" | %s: track mute"),tui_bind_keys(tui_bind_change_mute,TOGGLE));
        wstring_printf(&m->details,L"%s\n",take.directory);
        wstring_appendsz(&m->details,tr("Tracks are mixed on one timeline; closing the TUI keeps playback running. Stop playback to change its output."));
        wstring_printf(&m->details,L"\n%s: %s\n",tr("Output"),*output?output:tr("system default"));
        if(current)wstring_printf(&m->details,trw(L"RSS %u KiB | CPU %.1f%% | underruns %u | clipped %u\n"),player.rss_kb,player.cpu_percent,(unsigned)player.underruns,(unsigned)player.clipped_samples);
        for(unsigned i=0;i<take.count;i++){wstring_printf(&m->items[12+i].wstr,trw(L"[%s] Track %u | %s"),tr(current&&(player.mute_mask&(1u<<i))?"MUTED":"PLAY"),i+1,take.tracks[i].source);wstring_printf(&m->details,trw(L"Track %u | gaps %.3f s | %s"),i+1,take.tracks[i].gaps/(double)take.rate,take.tracks[i].source);wstring_appendwc(&m->details,L'\n');}return;
    }
    if(view==CREATE){unsigned count=0;for(unsigned i=0;i<n_nodes;i++)count+=marked[i];wstring_printf(&m->header,trw(L"Select sources (%u/8)"),count);wstring_printf(&m->items[0].wstr,trw(L"Start 10-second cache"));wstring_printf(&m->items[1].wstr,trw(L"Start 30-second cache"));for(unsigned i=0;i<n_nodes;i++)wstring_printf(&m->items[i+2].wstr,L"[%c] %s",marked[i]?'x':' ',nodes[i]);return;}
    wstring_printf(&m->header,trw(L"History %s"),selected);wstring_appendsz(&m->details,pending()?tr("operation pending"):tr("live"));
    wstring_printf(&m->items[0].wstr,trw(L"Export latest %u seconds"),history_seconds>=5?5:history_seconds?:1);wstring_printf(&m->items[1].wstr,trw(L"Export entire cache"));wstring_printf(&m->items[2].wstr,trw(L"%s continuous multitrack recording"),tr(recording?"Stop":"Start"));wstring_printf(&m->items[3].wstr,trw(L"Stop cache..."));wstring_printf(&m->items[4].wstr,trw(L"Back to sessions"));
    if(pending()){wstring_printf(&m->items[5].wstr,trw(L"Waiting for operation to finish..."));return;}
    struct capture_reply reply;int result=capture_request(selected,CAPTURE_STATUS,NULL,0,80,&reply);if(result<0){wstring_printf(&m->items[5].wstr,trw(L"Session unavailable: %s"),strerror(-result));return;}
    struct spa_json root=SPA_JSON_INIT(reply.text,strlen(reply.text)),object;if(spa_json_enter_object(&root,&object)<=0)return;
    recording=number(&object,"recording")!=0;const char *v;int len=spa_json_object_find(&object,"recording",&v);if(len>0)spa_json_parse_bool(v,len,&recording);history_seconds=number(&object,"history_seconds");
    wstring_clear(&m->items[2].wstr);wstring_printf(&m->items[2].wstr,trw(L"%s continuous multitrack recording"),tr(recording?"Stop":"Start"));
    wstring_printf(&m->items[5].wstr,trw(L"Cache %.1f / %u s | RSS %.0f KiB | CPU %.1f%% of one core"),number(&object,"buffered_seconds"),history_seconds,number(&object,"rss_kb"),number(&object,"cpu_percent_one_core"));
    wstring_printf(&m->items[6].wstr,trw(L"Recording %s | %.1f s | %.2f MiB | disk free %.1f MiB"),tr(recording?"active":"stopped"),number(&object,"recorded_seconds"),number(&object,"recorded_bytes")/1048576,number(&object,"disk_free_bytes")/1048576);
    char value[4096];string(&object,"recording_directory",value,sizeof(value));wstring_printf(&m->items[7].wstr,trw(L"Files: %s"),*value?value:tr("no recording yet"));string(&object,"last_error",value,sizeof(value));wstring_printf(&m->items[8].wstr,trw(L"Last error: %s"),*value?tr(value):tr("none"));
    char key[64];while((len=spa_json_object_next(&object,key,sizeof(key),&v))>0)if(!strcmp(key,"tracks")){struct spa_json tracks;spa_json_enter(&object,&tracks);unsigned index=0;while((len=spa_json_next(&tracks,&v))>0&&index<8){struct spa_json track;spa_json_enter(&tracks,&track);bool available=false;len=spa_json_object_find(&track,"available",&v);if(len>0)spa_json_parse_bool(v,len,&available);string(&track,"source",value,sizeof(value));wstring_printf(&m->items[9+index].wstr,trw(L"%u %s | drops %.0f gaps %.0f | %s"),index+1,tr(available?"audio":"missing"),number(&track,"dropped_frames"),number(&track,"gap_frames"),value);index++;}break;}
}
bool recording_ui_poll(void){capture_reap();bool changed=false;
    if(refresh_library&&!tui_input_active()){refresh_library=false;if(view==LIBRARY)open_library();changed=true;}
    if(starting_pending){int result=capture_child_poll(&starting);if(result!=-EAGAIN||diagnostics_now_ns()>deadline){starting_pending=false;if(result||diagnostics_now_ns()>deadline){capture_child_cancel(&starting);tui_notice_error(tr("Cannot start history; check source availability and the history worker log"));}else tui_notice(tr("Audio history started; cache continues after closing the TUI"));changed=true;}}
    if(command_pid){if(error_fd>=0&&error_size<sizeof(command_error)-1){ssize_t n=read(error_fd,command_error+error_size,sizeof(command_error)-1-error_size);if(n>0){error_size+=n;command_error[error_size]=0;}}int status;pid_t result=waitpid(command_pid,&status,WNOHANG);if(result>0){command_pid=0;if(error_fd>=0)close(error_fd);error_fd=-1;if(!WIFEXITED(status)||WEXITSTATUS(status))tui_notice_error(*command_error?command_error:tr(command_playback?"Playback operation failed":"Recording operation failed"));else{char text[4352];snprintf(text,sizeof(text),tr(command_playback?"Playback operation completed%s%s":"Recording operation completed%s%s"),*command_path?": ":"",command_path);tui_notice(text);}changed=true;if(quit_pending){quit_pending=false;tui_bind_quit((union tui_bind_data){0});}}}
    if(view!=CLOSED&&tui.menu_active&&diagnostics_now_ns()-last_poll>=250000000ull){last_poll=diagnostics_now_ns();update();changed=true;}return changed;
}
bool recording_ui_key(wint_t key){if(view==CLOSED)return false;if(pending()&&key!=27&&key!=KEY_RESIZE&&key!='q'){tui_notice_progress(tr(command_playback?"Playback operation in progress":"Recording operation in progress"));return true;}
    if(view==TAKE&&key==' '){struct tui_menu_item item={.data.uint=0};choose_take(tui.menu,&item);return true;}
    const struct tui_bind *bind=map_get(&config.binds,key);
    if(view==TAKE&&bind&&bind->func==tui_bind_change_mute&&tui.menu->selected>=12){
        if(bind->data.change_mode==TOGGLE)choose_take(tui.menu,&tui.menu->items[tui.menu->selected]);
        else{unsigned track=tui.menu->selected-12;control(&(struct playback_request){.operation=PLAYBACK_MUTE,.track=track+1,.enabled=bind->data.change_mode==ENABLE});update();}
        return true;
    }
    if(key==' '&&view==CREATE){choose_create(tui.menu,&tui.menu->items[tui.menu->selected]);return true;}return false;}
void tui_bind_manage_recording(union tui_bind_data data){tui_bind_cancel_selection((union tui_bind_data){0});open_list();}
