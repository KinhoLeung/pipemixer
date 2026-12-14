#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <spa/utils/json.h>
#include "automation.h"
#include "automation-config.h"
#include "automation-document.h"
#include "config.h"
#include "diagnostics.h"
#include "i18n.h"
#include "labels.h"
#include "macros.h"
#include "monitor.h"
#include "pw/graph.h"
#include "pw/managed.h"
#include "route-rules.h"
#include "scene.h"
#include "tui/automation-editor.h"
#include "tui/help.h"
#include "tui/input.h"
#include "tui/number.h"
#include "tui/text.h"
#include "tui/tui.h"
#include "utils.h"

typedef struct auto_json J;
enum page { CONFIG, RULES, RULE, TRIGGER, MIDI_TRIGGER, OSC, MIDI, CONDITION, CONDITIONS, ACTIONS, ACTION };
enum operation { FIELD, OPEN, SAVE, ADD_RULE, ADD_ACTION, ADD_CONDITION, BACK, RELOAD, DISCARD,
    DUPLICATE, DELETE, MOVE_UP, MOVE_DOWN, CONDITION_KIND, ACTION_KIND, TRIGGER_KIND, CLEAR_GATE, LEARN };
enum field_type { TEXT, NUMBER, BOOLEAN, CHOICE, TARGET, SOURCE, COMPARISON };
enum target_kind { NODE, EFFECT, SCENE, ROUTE, MONITOR, OUTPUT_PORT, INPUT_PORT, PARAMETER, SOURCE_OR_OFF };
struct frame { enum page page; J *node, *owner; const char *key; unsigned index, selected; bool owned; };
struct row {
    enum operation op; enum field_type type; enum page page;
    enum target_kind target_kind; J *node; const char *key, *label, *unit;
    const char *const *choices; unsigned count, index; double low, high; bool whole;
};
#define ROW_LIMIT 512
static struct automation_document *doc;
static struct frame stack[32]; static unsigned depth;
static struct row rows[ROW_LIMIT], field; static unsigned count;
static bool dirty, quitting;
static char focus[512], validation[256];
static enum { NORMAL, CHOICES, CONFIRM, LEARNING } mode;
static char choices[256][512], captions[256][1024]; static unsigned n_choices;
static const char *choice_title, *question;
static void (*choice_apply)(unsigned), (*confirmed)(void);
static unsigned pending_kind;
static bool adding_action;
static uint64_t last;
static unsigned shown_depth; static int shown_mode=-1;
static struct automation_reply *learn_reply;
static char learn_token[128],learn_state[24],learn_type[16],learn_edge[16];
static unsigned learn_channel,learn_number,learn_remaining;
static bool learn_owned;
static J *learn_target;
static const char *const action_types[] = { "volume", "mute", "parameter", "fade-volume", "fade-parameter", "scene", "route-rule", "monitor-source", "monitor-solo", "wait" };
static const char *const action_names[] = { "Set volume", "Set mute", "Set effect parameter", "Fade volume", "Fade effect parameter", "Load scene", "Enable routing rule", "Set monitor source", "Set monitor Solo", "Wait" };
static const char *const condition_types[] = { "all", "any", "not", "present", "mute", "volume", "parameter", "level", "link", "default", "elapsed_ms" };
static const char *const condition_names[] = { "All conditions (AND)", "Any condition (OR)", "Invert condition (NOT)", "Node present", "Node muted", "Volume threshold", "Effect parameter threshold", "RMS level threshold", "Port connection", "Default device", "Elapsed time" };
static const char *const trigger_names[] = { "Condition changes", "OSC address", "MIDI message", "Periodic interval" };
static const char *const midi_types[] = { "cc", "note", "program" };
static const char *const edges[] = { "press", "release", "any" };
static const char *const curves[] = { "linear", "smooth" };
static const char *const directions[] = { "sink", "source" };

static void render(void);
static void learning_stop(void);
static void learning_start(void);
static void learning_poll(void);
static void select_row(struct tui_menu *menu, struct tui_menu_item *pick);
static struct frame *current(void) { return &stack[depth - 1]; }
static J *get(const J *j, const char *key) { return auto_json_get(j, key); }
static const char *text(const J *j, const char *key, const char *fallback) {
    J *v = get(j, key); return v && v->type == AJ_STRING ? v->text : fallback;
}
static double number(const J *j, const char *key, double fallback) {
    J *v = get(j, key); return v && v->type == AJ_NUMBER ? v->number : fallback;
}
static bool boolean(const J *j, const char *key, bool fallback) {
    J *v = get(j, key); return v && v->type == AJ_BOOLEAN ? v->boolean : fallback;
}
static void changed(void) { dirty = true; validation[0] = 0; }
static void put(J *j, const char *key, J *value) {
    if (auto_json_set(j, key, value) < 0) tui_notice_error(strerror(ENOMEM));
}
static J *ensure(J *parent, const char *key, enum auto_json_type type) {
    J *j = get(parent, key);
    if (!j) { j = auto_json_new(type); put(parent, key, j); }
    return j;
}
static void push(enum page page, J *node, J *owner, const char *key, unsigned index) {
    if (depth >= SIZEOF_ARRAY(stack)) { tui_notice_error(tr("Condition nesting limit reached")); return; }
    current()->selected = tui.menu ? tui.menu->selected : 0;
    stack[depth++] = (struct frame){.page=page, .node=node, .owner=owner, .key=key, .index=index};
    render();
}
static unsigned condition_kind(const J *j) {
    for (unsigned i = 0; i < 3; i++) if (get(j, condition_types[i])) return i;
    if (get(j, "elapsed_ms")) return 10;
    for (unsigned i = 3; i < 10; i++) if (streq(text(j,"type",""), condition_types[i])) return i;
    return 10;
}
static unsigned action_kind(const J *j) {
    for (unsigned i = 0; i < SIZEOF_ARRAY(action_types); i++) if (streq(text(j,"type",""), action_types[i])) return i;
    return AUTO_WAIT;
}
static unsigned trigger_kind(const J *rule) {
    J *j = get(rule,"trigger");
    return get(j,"osc") ? TRIGGER_OSC : get(j,"midi") ? TRIGGER_MIDI : get(j,"interval_ms") ? TRIGGER_INTERVAL : TRIGGER_CONDITION;
}
static J *condition_new(unsigned kind) {
    J *j = auto_json_new(AJ_OBJECT);
    if (!j) return NULL;
    if (kind < 3) {
        J *child = condition_new(10);
        if (kind == 2) put(j,"not",child);
        else { J *array = auto_json_new(AJ_ARRAY); auto_json_append(array,child); put(j,condition_types[kind],array); }
    } else if (kind == 10) put(j,"elapsed_ms",auto_json_number(60000));
    else {
        put(j,"type",auto_json_string(condition_types[kind]));
        put(j,"target",auto_json_string(*focus ? focus : "node.name"));
        if (kind == 3 || kind == 4 || kind == 8) put(j,"value",auto_json_boolean(true));
        if (kind == 5 || kind == 6 || kind == 7) {
            put(j,"above",auto_json_number(kind == 7 ? -35 : kind == 5 ? 50 : .5));
            put(j,"hysteresis",auto_json_number(kind == 7 ? 4 : 0));
        }
        if (kind == 6) { put(j,"target",auto_json_string("effect1")); put(j,"parameter",auto_json_string("gain1:Mult")); }
        if (kind == 8) { put(j,"target",auto_json_string("node.name:capture_FL")); put(j,"input",auto_json_string("node.name:playback_FL")); }
        if (kind == 9) put(j,"parameter",auto_json_string("sink"));
    }
    return j;
}
static J *action_new(unsigned kind) {
    J *j = auto_json_new(AJ_OBJECT); if (!j) return NULL;
    put(j,"type",auto_json_string(action_types[kind]));
    if (kind != AUTO_WAIT) put(j,"target",auto_json_string(*focus ? focus : "node.name"));
    if (kind == AUTO_PARAMETER || kind == AUTO_FADE_PARAMETER) {
        put(j,"target",auto_json_string("effect1")); put(j,"parameter",auto_json_string("gain1:Mult"));
    }
    if (kind == AUTO_MONITOR_SOURCE || kind == AUTO_MONITOR_SOLO) { put(j,"target",auto_json_string("monitor1")); put(j,"parameter",auto_json_string("off")); }
    if (kind == AUTO_SCENE) put(j,"target",auto_json_string("scene1"));
    if (kind == AUTO_ROUTE_RULE) put(j,"target",auto_json_string("route1"));
    if (kind == AUTO_VOLUME || kind == AUTO_FADE_VOLUME) put(j,"value",auto_json_number(100));
    if (kind == AUTO_PARAMETER || kind == AUTO_FADE_PARAMETER) put(j,"value",auto_json_number(1));
    if (kind == AUTO_MUTE || kind == AUTO_ROUTE_RULE) put(j,"value",auto_json_boolean(false));
    if (kind == AUTO_WAIT || kind == AUTO_FADE_VOLUME || kind == AUTO_FADE_PARAMETER) put(j,"duration_ms",auto_json_number(1000));
    return j;
}
static void replace(J *object, J *next) {
    if (!next) { tui_notice_error(strerror(ENOMEM)); return; }
    char *key = object->key;
    for (unsigned i=0;i<object->count;i++) auto_json_free(object->items[i]);
    free(object->items); free(object->text);
    *object = *next; object->key = key; free(next->key); free(next); changed();
}
static void request_confirmation(const char *message, void (*callback)(void)) {
    current()->selected = tui.menu->selected; question=message; confirmed=callback; mode=CONFIRM; render();
}
static void choices_open(const char *title, const char *const *values, const char *const *names, unsigned n, void (*apply)(unsigned)) {
    current()->selected = tui.menu->selected; choice_title=title; n_choices=MIN(n,256u); choice_apply=apply;
    for (unsigned i=0;i<n_choices;i++) { snprintf(choices[i],512,"%s",values[i]); snprintf(captions[i],1024,"%s",names ? names[i] : values[i]); }
    mode=CHOICES; render();
}
static void add_row(struct row row, const char *value) {
    if (count >= ROW_LIMIT) return;
    rows[count]=row;
    if (value) wstring_printf(&tui.menu->items[count].wstr,L"%s: %s",tr(row.label),value);
    else wstring_appendsz(&tui.menu->items[count].wstr,tr(row.label));
    tui.menu->items[count].data.uint=count; count++;
}
static void op(enum operation operation, const char *label) { add_row((struct row){.op=operation,.label=label},NULL); }
static void scalar(J *object, const char *key, const char *label, enum field_type type, double low, double high, bool whole, const char *unit) {
    struct row r={.op=FIELD,.node=object,.key=key,.label=label,.type=type,.low=low,.high=high,.whole=whole,.unit=unit};
    char value[1400];
    if(type==NUMBER) snprintf(value,sizeof(value),"%g %s",number(object,key,streq(key,"channel")?1:streq(key,"release_ms")?number(object,"hold_ms",0):0),unit ?: "");
    else if(type==BOOLEAN) snprintf(value,sizeof(value),"%s",tr(boolean(object,key,streq(key,"enabled"))?"on":"off"));
    else snprintf(value,sizeof(value),"%s",text(object,key,streq(key,"curve")?"linear":streq(key,"edge")?"press":""));
    add_row(r,value);
}
static void target_field(J *object,const char *key,const char *label,enum target_kind kind) {
    scalar(object,key,label,TARGET,0,0,false,NULL); rows[count-1].target_kind=kind;
}
static void choice_field(J *object,const char *key,const char *label,const char *const *values,unsigned n) {
    scalar(object,key,label,CHOICE,0,0,false,NULL); rows[count-1].choices=values; rows[count-1].count=n;
}
static void submenu(J *parent,const char *key,const char *label,enum page page) {
    add_row((struct row){.op=OPEN,.node=parent,.key=key,.label=label,.page=page},NULL);
}
static void indexed(J *array,unsigned index,const char *label,enum page page) {
    add_row((struct row){.op=OPEN,.node=array,.index=index,.page=page,.label=label},NULL);
}

static const char *page_title(enum page page) {
    static const char *const titles[]={"Automation configuration","Automation rules","Edit automation rule","Edit trigger","MIDI mapping","OSC settings","MIDI settings","Edit condition","Condition children","Action sequence","Edit action"};
    return titles[page];
}
static void render(void) {
    if (!doc || !tui.menu) return;
    struct tui_menu *m=tui.menu; count=0;
    if(mode==NORMAL && shown_mode==NORMAL && shown_depth==depth) current()->selected=m->selected;
    shown_depth=depth; shown_mode=mode;
    for(unsigned i=0;i<m->n_items;i++) wstring_clear(&m->items[i].wstr);
    wstring_clear(&m->header); wstring_clear(&m->details);
    tui_menu_controls(m,"edit",NULL);
    wstring_appendsz(&m->hint," | "); wstring_appendsz(&m->hint,tr("Draft; save from configuration page"));
    wstring_printf(&m->details,L"%s\n%s\n%s",doc->path,tr("Edits stay in this draft until Save configuration. Running rules reload after saving."),tr("Reload cancels owned fades and resets rule state; new rules start disabled."));
    if(*validation) wstring_printf(&m->details,L"\n%s",validation);
    if(mode==CONFIRM) {
        wstring_appendsz(&m->header,tr(question)); op(BACK,"Keep editing"); op(SAVE,"Confirm");
    } else if(mode==CHOICES) {
        wstring_appendsz(&m->header,tr(choice_title));
        for(unsigned i=0;i<n_choices;i++) { op(FIELD,captions[i]); rows[count-1].index=i; }
        op(BACK,"Back");
    } else if(mode==LEARNING) {
        wstring_appendsz(&m->header,tr("MIDI learn"));
        wstring_printf(&m->details,L"\n%s\n%s",tr("Learning shares the engine's MIDI reader and temporarily suppresses MIDI actions in this scope."),tr("Captured messages only update the draft after confirmation; save separately to apply."));
        wstring_printf(&m->details,L"\nMIDI: %s",text(get(doc->root,"midi"),"device",""));
        if(streq(learn_state,"captured")) {
            op(FIELD,"Use learned mapping"); op(FIELD,"Listen again"); op(BACK,"Cancel learning");
            op(FIELD,""); wstring_printf(&m->items[count-1].wstr,trw(L"%s | channel %u | number %u | %s"),tr(learn_type),learn_channel,learn_number,tr(learn_edge));
            op(FIELD,""); wstring_printf(&m->items[count-1].wstr,trw(L"Learning expires in %u seconds"),(learn_remaining+999)/1000);
        } else if(streq(learn_state,"waiting")) {
            op(BACK,"Cancel learning"); op(FIELD,"Operate a MIDI knob, key or program button...");
            op(FIELD,""); wstring_printf(&m->items[count-1].wstr,trw(L"Learning expires in %u seconds"),(learn_remaining+999)/1000);
        } else {
            op(BACK,"Back"); op(FIELD,streq(learn_state,"expired")?"MIDI learning timed out":streq(learn_state,"disconnected")?"MIDI device disconnected":streq(learn_state,"cancelled")?"MIDI learning cancelled; configuration or owner changed":"MIDI learning unavailable");
        }
    } else {
        struct frame *f=current(); J *j=f->node;
        wstring_printf(&m->header,L"%s | %s",tr(page_title(f->page)),tr(dirty||!doc->existed?"Unsaved draft":"Saved configuration"));
        switch(f->page) {
        case CONFIG:
            op(SAVE,"Save configuration"); submenu(j,"rules","Rules...",RULES);
            submenu(j,"osc","OSC settings...",OSC); submenu(j,"midi","MIDI device...",MIDI);
            op(RELOAD,"Reload configuration from disk..."); op(DISCARD,"Close editor"); break;
        case RULES:
            op(ADD_RULE,"Add rule...");
            for(unsigned i=0;i<j->count;i++) { char caption[256]; snprintf(caption,sizeof(caption),"[%s] %s",tr(boolean(j->items[i],"enabled",true)?"on":"off"),text(j->items[i],"name","")); indexed(j,i,caption,RULE); }
            break;
        case RULE:
            scalar(j,"name","Rule ID",TEXT,0,0,false,NULL); scalar(j,"enabled","Enabled",BOOLEAN,0,0,false,NULL);
            scalar(j,"priority","Priority",NUMBER,-1000000,1000000,true,NULL);
            submenu(j,NULL,"Trigger...",TRIGGER); submenu(j,"when","Conditions / gate...",CONDITION);
            submenu(j,"actions","Actions...",ACTIONS); submenu(j,"otherwise","Otherwise actions...",ACTIONS);
            scalar(j,"on_start","Run on startup",BOOLEAN,0,0,false,NULL);
            scalar(j,"hold_ms","Hold time",NUMBER,0,3600000,true,"ms");
            scalar(j,"release_ms","Release time",NUMBER,0,3600000,true,"ms");
            scalar(j,"cooldown_ms","Cooldown",NUMBER,0,3600000,true,"ms");
            op(DUPLICATE,"Duplicate rule"); op(DELETE,"Delete rule..."); break;
        case TRIGGER: {
            unsigned kind=trigger_kind(j); add_row((struct row){.op=TRIGGER_KIND,.label="Trigger type"},tr(trigger_names[kind]));
            J *trigger=get(j,"trigger");
            if(kind==TRIGGER_OSC) scalar(trigger,"osc","OSC address",TEXT,0,0,false,NULL);
            else if(kind==TRIGGER_MIDI) submenu(trigger,"midi","MIDI mapping...",MIDI_TRIGGER);
            else if(kind==TRIGGER_INTERVAL) scalar(trigger,"interval_ms","Interval",NUMBER,100,86400000,true,"ms");
            break;
        }
        case MIDI_TRIGGER:
            choice_field(j,"type","MIDI message type",midi_types,3);
            scalar(j,"channel","MIDI channel",NUMBER,1,16,true,NULL); scalar(j,"number","MIDI number",NUMBER,0,127,true,NULL);
            choice_field(j,"edge","MIDI edge",edges,3); op(LEARN,"Learn MIDI message..."); break;
        case OSC:
            scalar(j,"bind","Listen address (IPv4)",TEXT,0,0,false,NULL);
            scalar(j,"port","OSC port (0 disables)",NUMBER,0,65535,true,NULL);
            scalar(j,"direct","Direct OSC controls",BOOLEAN,0,0,false,NULL); break;
        case MIDI:
            scalar(j,"device","RawMIDI device (empty disables)",TEXT,0,0,false,NULL); break;
        case CONDITION: {
            if(!j) { op(ADD_CONDITION,"Add condition..."); break; }
            unsigned kind=condition_kind(j);
            add_row((struct row){.op=CONDITION_KIND,.label="Condition type"},tr(condition_names[kind]));
            if(kind<2) submenu(j,condition_types[kind],"Children...",CONDITIONS);
            else if(kind==2) submenu(j,"not","Child condition...",CONDITION);
            else if(kind==10) scalar(j,"elapsed_ms","Elapsed time",NUMBER,0,86400000,false,"ms");
            else {
                target_field(j,"target",kind==8?"Output port":"Target",kind==6?EFFECT:kind==8?OUTPUT_PORT:NODE);
                if(kind==6) target_field(j,"parameter","Effect parameter",PARAMETER);
                if(kind==9) choice_field(j,"parameter","Default device type",directions,2);
                if(kind==8) target_field(j,"input","Input port",INPUT_PORT);
                if(kind==3||kind==4||kind==8) scalar(j,"value","Expected state",BOOLEAN,0,0,false,NULL);
                if(kind==5||kind==6||kind==7) {
                    add_row((struct row){.op=FIELD,.type=COMPARISON,.node=j,.label="Comparison"},tr(get(j,"below")?"below":"above"));
                    double low=kind==5?0:kind==7?-120:-1000000,high=kind==5?150:kind==7?24:1000000;
                    const char *unit=kind==5?"%":kind==7?"dBFS":tui_parameter_unit(text(j,"parameter",""));
                    scalar(j,get(j,"below")?"below":"above","Threshold",NUMBER,low,high,false,unit);
                    scalar(j,"hysteresis","Hysteresis",NUMBER,0,high-low,false,unit);
                }
            }
            if(f->owner && f->owner->type==AJ_ARRAY) op(DELETE,"Delete condition...");
            if(f->key&&streq(f->key,"when")&&trigger_kind(f->owner)!=TRIGGER_CONDITION) op(CLEAR_GATE,"Remove gate (always)");
            break;
        }
        case CONDITIONS:
            op(ADD_CONDITION,"Add child condition...");
            for(unsigned i=0;i<j->count;i++) { char caption[256]; snprintf(caption,sizeof(caption),"%u. %s",i+1,tr(condition_names[condition_kind(j->items[i])])); indexed(j,i,caption,CONDITION); }
            break;
        case ACTIONS:
            op(ADD_ACTION,"Add action...");
            for(unsigned i=0;i<j->count;i++) { char caption[1024]; snprintf(caption,sizeof(caption),"%u. %s | %s",i+1,tr(action_names[action_kind(j->items[i])]),text(j->items[i],"target","")); indexed(j,i,caption,ACTION); }
            break;
        case ACTION: {
            unsigned kind=action_kind(j); add_row((struct row){.op=ACTION_KIND,.label="Action type"},tr(action_names[kind]));
            bool numeric=kind==AUTO_VOLUME||kind==AUTO_PARAMETER||kind==AUTO_FADE_VOLUME||kind==AUTO_FADE_PARAMETER;
            if(kind!=AUTO_WAIT) target_field(j,"target","Target",kind==AUTO_PARAMETER||kind==AUTO_FADE_PARAMETER?EFFECT:kind==AUTO_SCENE?SCENE:kind==AUTO_ROUTE_RULE?ROUTE:kind==AUTO_MONITOR_SOURCE||kind==AUTO_MONITOR_SOLO?MONITOR:NODE);
            if(kind==AUTO_PARAMETER||kind==AUTO_FADE_PARAMETER) target_field(j,"parameter","Effect parameter",PARAMETER);
            if(kind==AUTO_MONITOR_SOURCE||kind==AUTO_MONITOR_SOLO) target_field(j,"parameter","Monitor source",SOURCE_OR_OFF);
            if(numeric||kind==AUTO_MUTE) add_row((struct row){.op=FIELD,.type=SOURCE,.node=j,.label="Value source"},tr(streq(text(j,"value",""),"input")?"External input":"Fixed value"));
            if(numeric) {
                double low=kind==AUTO_VOLUME||kind==AUTO_FADE_VOLUME?0:-1000000,high=low==0?150:1000000;
                const char *unit=low==0?"%":tui_parameter_unit(text(j,"parameter",""));
                bool whole=false;
                if(kind==AUTO_PARAMETER||kind==AUTO_FADE_PARAMETER) {
                    const struct graph_node *node=managed_find("effect",text(j,"target",""),"input");
                    const struct graph_control *control=node?graph_control_find(node,text(j,"parameter","")):NULL;
                    if(control&&control->has_info) { low=fmax(low,control->minimum); high=fmin(high,control->maximum); whole=control->type==SPA_TYPE_Int||control->type==SPA_TYPE_Bool; }
                }
                if(streq(text(j,"value",""),"input")) { scalar(j,"min","Input 0 maps to",NUMBER,low,high,whole,unit); scalar(j,"max","Input 1 maps to",NUMBER,low,high,whole,unit); }
                else scalar(j,"value","Value",NUMBER,low,high,whole,unit);
            } else if(kind==AUTO_ROUTE_RULE || (kind==AUTO_MUTE&&!streq(text(j,"value",""),"input"))) scalar(j,"value","Value",BOOLEAN,0,0,false,NULL);
            if(kind==AUTO_WAIT||kind==AUTO_FADE_VOLUME||kind==AUTO_FADE_PARAMETER) scalar(j,"duration_ms","Duration",NUMBER,kind==AUTO_WAIT?1:20,3600000,true,"ms");
            if(kind==AUTO_FADE_VOLUME||kind==AUTO_FADE_PARAMETER) choice_field(j,"curve","Curve",curves,2);
            op(MOVE_UP,"Move action up"); op(MOVE_DOWN,"Move action down"); op(DUPLICATE,"Duplicate action"); op(DELETE,"Delete action..."); break;
        }
        }
        op(BACK,"Back");
    }
    unsigned selection = mode == NORMAL ? current()->selected : m->selected;
    m->selected = count ? MIN(selection,count-1) : 0;
    if(mode==CHOICES && m->selected<n_choices) wstring_printf(&m->details,L"\n%s",choices[m->selected]);
    tui_menu_resize(m,tui.term_width,tui.term_height);
}

static void learning_string(struct spa_json *object,const char *key,char *out,size_t capacity) {
    const char *value; int length=spa_json_object_find(object,key,&value); out[0]=0;
    if(length>0) spa_json_parse_stringn(value,length,out,capacity);
}
static unsigned learning_number(struct spa_json *object,const char *key) {
    const char *value; int length=spa_json_object_find(object,key,&value),number=0;
    if(length>0) spa_json_parse_int(value,length,&number);
    return number<0?0:(unsigned)number;
}
static void learning_decode(void) {
    struct spa_json parser=SPA_JSON_INIT(learn_reply->text,strlen(learn_reply->text)),object;
    if(spa_json_enter_object(&parser,&object)<=0) { snprintf(learn_state,sizeof(learn_state),"unavailable"); return; }
    learning_string(&object,"state",learn_state,sizeof(learn_state));
    learning_string(&object,"type",learn_type,sizeof(learn_type));
    learning_string(&object,"edge",learn_edge,sizeof(learn_edge));
    learn_channel=learning_number(&object,"channel"); learn_number=learning_number(&object,"number"); learn_remaining=learning_number(&object,"remaining_ms");
}
static void learning_stop(void) {
    if(learn_owned&&learn_reply) {
        struct automation_request request={.operation=AUTOMATION_MIDI_LEARN_CANCEL};
        snprintf(request.parameter,sizeof(request.parameter),"%s",learn_token);
        automation_request(&request,learn_reply,80);
    }
    learn_owned=false;
}
static void learning_start(void) {
    learning_stop();
    const char *device=text(get(doc->root,"midi"),"device","");
    if(!*device) { tui_notice_error(tr("Save MIDI device settings and start the engine before learning")); return; }
    if(!learn_reply) learn_reply=calloc(1,sizeof(*learn_reply));
    if(!learn_reply) { tui_notice_error(strerror(ENOMEM)); return; }
    struct automation_request request={.operation=AUTOMATION_MIDI_LEARN_START,.duration_ms=15000};
    snprintf(learn_token,sizeof(learn_token),"%ld-%llu",(long)getpid(),(unsigned long long)diagnostics_now_ns());
    snprintf(request.target,sizeof(request.target),"%s",device); snprintf(request.parameter,sizeof(request.parameter),"%s",learn_token);
    int result=automation_request(&request,learn_reply,120);
    if(result<0) {
        tui_notice_error(result==-EBUSY?tr("MIDI learning is already in use by another editor"):
            result==-EINVAL?tr("Restart the automation engine to enable MIDI learning"):
            result==-ENODEV||result==-ENOENT||result==-ECONNREFUSED?tr("Save MIDI device settings and start the engine before learning"):strerror(-result));
        return;
    }
    current()->selected=tui.menu->selected; learn_target=current()->node;
    learn_owned=true; learning_decode(); mode=LEARNING; tui.menu->selected=0; render();
}
static void learning_poll(void) {
    if(!learn_owned) return;
    struct automation_request request={.operation=AUTOMATION_MIDI_LEARN_STATUS};
    snprintf(request.parameter,sizeof(request.parameter),"%s",learn_token);
    if(automation_request(&request,learn_reply,80)<0) snprintf(learn_state,sizeof(learn_state),"unavailable");
    else learning_decode();
}
static void learned_apply(void) {
    if(!streq(learn_state,"captured")||learn_channel<1||learn_channel>16||learn_number>127
        ||(!streq(learn_type,"cc")&&!streq(learn_type,"note")&&!streq(learn_type,"program"))) return;
    /* Recheck the lease after a long pause or an outside configuration change. */
    learning_poll(); if(!streq(learn_state,"captured")) { render(); return; }
    put(learn_target,"type",auto_json_string(learn_type)); put(learn_target,"channel",auto_json_number(learn_channel));
    put(learn_target,"number",auto_json_number(learn_number)); put(learn_target,"edge",auto_json_string(learn_edge));
    learning_stop(); mode=NORMAL; changed(); render();
}

static void synchronize_settings(void) {
    struct frame *f=current();
    if(f->page==OSC) put(doc->root,"osc",auto_json_clone(f->node));
    if(f->page==MIDI) {
        if(*text(f->node,"device","")) put(doc->root,"midi",auto_json_clone(f->node));
        else auto_json_remove(doc->root,"midi");
    }
    changed(); render();
}
static int apply_text(const char *value) {
    if(!doc) return -ESTALE;
    if(streq(field.key,"name")) {
        if(!managed_valid_name(value)) return -EINVAL;
        J *rules=get(doc->root,"rules");
        for(unsigned i=0;i<rules->count;i++) if(rules->items[i]!=field.node && streq(text(rules->items[i],"name",""),value)) return -EEXIST;
    } else if(streq(field.key,"bind")) { struct in_addr address; if(inet_pton(AF_INET,value,&address)!=1) return -EINVAL; }
    else if(streq(field.key,"device")) { if(*value && *value!='/') return -EINVAL; }
    else if(streq(field.key,"osc")) { if(*value!='/' || strpbrk(value," *?[]{}#,\t\r\n")) return -EINVAL; }
    else if(field.type==TARGET) {
        if(!*value || !strncmp(value,"id:",3) || !strncmp(value,"serial:",7)) return -EINVAL;
        if((field.target_kind==EFFECT||field.target_kind==SCENE||field.target_kind==ROUTE) && !managed_valid_name(value)) return -EINVAL;
        if(field.target_kind==MONITOR && !monitor_valid_name(value)) return -EINVAL;
    }
    int result=auto_json_set(field.node,field.key,auto_json_string(value));
    if(!result) synchronize_settings();
    return result;
}
static int apply_number(double value) {
    if(!doc) return -ESTALE;
    int result=auto_json_set(field.node,field.key,auto_json_number(value));
    if(!result) synchronize_settings();
    return result;
}
static void input_details(struct wstring *details) {
    wstring_printf(details,L"%s\n%s",tr("Edits stay in this draft until Save configuration. Running rules reload after saving."),tr("Choose existing targets or enter stable names; display names are not identifiers."));
    if(streq(field.key,"name")) wstring_printf(details,L"\n%s",tr("Rule IDs use 1-48 ASCII letters, digits, - or _."));
}
static void edit_text(void) {
    size_t limit=streq(field.key,"name")?48:streq(field.key,"bind")?15:(streq(field.key,"osc")||streq(field.key,"parameter"))?127:511;
    tui_input_open(field.label,text(field.node,field.key,""),limit,apply_text,input_details);
}
static void pick_target(unsigned index) {
    if(index==0) { mode=NORMAL; render(); edit_text(); return; }
    int result=apply_text(choices[index]); if(result<0) tui_notice_error(strerror(-result));
    mode=NORMAL; render();
}
static void add_target(const char *value,const char *caption) {
    if(n_choices>=256 || !value || strlen(value)>=512) return;
    for(unsigned i=1;i<n_choices;i++) if(streq(choices[i],value)) return;
    snprintf(choices[n_choices],512,"%s",value);
    snprintf(captions[n_choices],1024,"%s",caption ?: value); n_choices++;
}
static void node_target(const struct graph_node *node,void *unused) {
    if(!graph_node_is_audio(node)) return;
    const char *kind=dict_get(&node->props,"pipemixer.kind"),*name=graph_node_name(node->id);
    if(name&&!strncmp(name,PIPEMIXER_INTERNAL_NODE_PREFIX,strlen(PIPEMIXER_INTERNAL_NODE_PREFIX))) return;
    if(field.target_kind==EFFECT) { if(streq(kind,"effect")) add_target(dict_get(&node->props,"pipemixer.group"),NULL); return; }
    const char *alias=labels_node_display(&node->props) ?: dict_get(&node->props,PW_KEY_NODE_DESCRIPTION) ?: name;
    char short_name[256],caption[1024]; tui_text_short(alias,80,short_name,sizeof(short_name));
    snprintf(caption,sizeof(caption),"%s | %s",short_name,name ?: ""); add_target(name,caption);
}
static void port_target(const struct graph_port *port,void *unused) {
    if(!graph_port_is_audio(port) || port->direction!=(field.target_kind==OUTPUT_PORT?PW_DIRECTION_OUTPUT:PW_DIRECTION_INPUT)) return;
    const char *node=graph_node_name(port->node_id),*name=dict_get(&port->props,PW_KEY_PORT_NAME);
    if(!node||!name||strlen(node)+strlen(name)+1>=512) return;
    if(!strncmp(node,PIPEMIXER_INTERNAL_NODE_PREFIX,strlen(PIPEMIXER_INTERNAL_NODE_PREFIX))) return;
    char value[512]; size_t length=strlen(node); memcpy(value,node,length); value[length]=':'; strcpy(value+length+1,name); add_target(value,NULL);
}
static void targets_open(void) {
    current()->selected=tui.menu->selected; n_choices=0; add_target("","Enter name manually...");
    if(field.target_kind==NODE||field.target_kind==EFFECT||field.target_kind==SOURCE_OR_OFF) {
        if(field.target_kind==SOURCE_OR_OFF) add_target("off","off");
        graph_foreach_node(node_target,NULL);
    } else if(field.target_kind==OUTPUT_PORT||field.target_kind==INPUT_PORT) graph_foreach_port(port_target,NULL);
    else if(field.target_kind==SCENE) {
        char **names=NULL; unsigned n=0; if(scene_list(&names,&n)==0) for(unsigned i=0;i<n;i++) { char caption[512]; labels_title("scene",names[i],caption,sizeof(caption)); add_target(names[i],caption); } scene_list_free(names,n);
    } else if(field.target_kind==ROUTE) {
        struct route_rule *rules=NULL; unsigned n=0; char error[256]={0};
        if(route_rules_load(&rules,&n,error,sizeof(error))==0) for(unsigned i=0;i<n;i++) { char caption[512]; labels_title("rule",rules[i].name,caption,sizeof(caption)); add_target(rules[i].name,caption); }
        route_rules_free(rules,n);
    } else if(field.target_kind==MONITOR) {
        struct monitor *monitors=NULL; unsigned n=0; char error[256]={0};
        if(monitors_load(&monitors,&n,error,sizeof(error))==0) for(unsigned i=0;i<n;i++) add_target(monitors[i].name,NULL);
        monitors_free(monitors,n);
    } else if(field.target_kind==PARAMETER) {
        const struct graph_node *node=managed_find("effect",text(field.node,"target",""),"input");
        bool fade=streq(text(field.node,"type",""),"fade-parameter");
        if(node) for(unsigned i=0;i<node->n_controls;i++) {
            const struct graph_control *p=&node->controls[i];
            if(p->writable&&p->visible&&p->has_info&&(!fade||p->type==SPA_TYPE_Float||p->type==SPA_TYPE_Double)) add_target(p->name,tr_parameter(p->name));
        }
    }
    choice_title="Select target"; choice_apply=pick_target; mode=CHOICES; tui.menu->selected=0; render();
}
static J *editing_rule(void) {
    for(unsigned i=depth;i>0;i--) if(stack[i-1].page==RULE) return stack[i-1].node;
    return NULL;
}
static void pick_field(unsigned index) {
    if(field.type==COMPARISON) {
        const char *old=get(field.node,"below")?"below":"above",*next=index?"below":"above";
        double value=number(field.node,old,0); auto_json_remove(field.node,old); put(field.node,next,auto_json_number(value));
    } else if(field.type==SOURCE) {
        J *rule=editing_rule(); unsigned kind=rule?trigger_kind(rule):TRIGGER_CONDITION;
        if(index && kind!=TRIGGER_MIDI && kind!=TRIGGER_OSC) { tui_notice_error(tr("External input requires a MIDI or OSC trigger")); return; }
        bool mute=action_kind(field.node)==AUTO_MUTE;
        put(field.node,"value",index?auto_json_string("input"):mute?auto_json_boolean(false):auto_json_number(0));
        if(index&&!mute) { put(field.node,"min",auto_json_number(0)); put(field.node,"max",auto_json_number(action_kind(field.node)==AUTO_VOLUME||action_kind(field.node)==AUTO_FADE_VOLUME?100:1)); }
        else { auto_json_remove(field.node,"min"); auto_json_remove(field.node,"max"); }
    } else put(field.node,field.key,auto_json_string(choices[index]));
    mode=NORMAL; synchronize_settings();
}
static void edit_field(struct row row) {
    field=row;
    if(row.type==TEXT) edit_text();
    else if(row.type==TARGET) targets_open();
    else if(row.type==NUMBER) tui_number_open(row.label,row.unit ?: "",number(row.node,row.key,streq(row.key,"channel")?1:streq(row.key,"release_ms")?number(row.node,"hold_ms",0):0),row.low,row.high,row.whole,apply_number);
    else if(row.type==BOOLEAN) {
        bool old=boolean(row.node,row.key,streq(row.key,"enabled"));
        if(streq(row.key,"on_start")&&!old&&trigger_kind(row.node)!=TRIGGER_CONDITION) { tui_notice_error(tr("Run on startup is only available for condition triggers")); return; }
        put(row.node,row.key,auto_json_boolean(!old)); synchronize_settings();
    } else if(row.type==CHOICE) choices_open(row.label,row.choices,NULL,row.count,pick_field);
    else if(row.type==COMPARISON) { static const char *const values[]={"above","below"}; choices_open(row.label,values,NULL,2,pick_field); }
    else if(row.type==SOURCE) { static const char *const values[]={"Fixed value","External input"}; choices_open(row.label,values,NULL,2,pick_field); }
}
static void next_name(char *name,const char *prefix) {
    J *rules=get(doc->root,"rules");
    for(unsigned n=1;n<10000;n++) {
        snprintf(name,49,"%.38s%u",prefix,n); bool exists=false;
        for(unsigned i=0;i<rules->count;i++) if(streq(name,text(rules->items[i],"name",""))) exists=true;
        if(!exists) return;
    }
}
static void add_rule(void) {
    J *array=current()->node;
    if(array->count>=AUTOMATION_RULE_LIMIT) { tui_notice_error(tr("Maximum 32 automation rules")); return; }
    J *rule=auto_json_new(AJ_OBJECT); char name[49]; next_name(name,"auto");
    put(rule,"name",auto_json_string(name)); put(rule,"enabled",auto_json_boolean(false));
    put(rule,"when",condition_new(10)); J *actions=auto_json_new(AJ_ARRAY); auto_json_append(actions,action_new(AUTO_WAIT)); put(rule,"actions",actions);
    if(auto_json_append(array,rule)<0) { tui_notice_error(strerror(ENOMEM)); return; }
    changed(); push(RULE,rule,array,NULL,array->count-1);
}
static void replace_kind_confirmed(void) {
    struct frame *f=current();
    if(f->page==CONDITION) replace(f->node,condition_new(pending_kind));
    else replace(f->node,action_new(pending_kind));
    render();
}
static void pick_kind(unsigned index) {
    mode=NORMAL;
    if(adding_action) {
        J *array=current()->node,*action=action_new(index); adding_action=false;
        if(auto_json_append(array,action)<0) { tui_notice_error(strerror(ENOMEM)); render(); return; }
        changed(); push(ACTION,action,array,NULL,array->count-1); return;
    }
    pending_kind=index;
    unsigned previous=current()->page==CONDITION?condition_kind(current()->node):action_kind(current()->node);
    if(previous==index) { render(); return; }
    if(current()->page==CONDITION&&previous<2&&index<2) {
        J *children=auto_json_clone(get(current()->node,condition_types[previous]));
        if(!children) { tui_notice_error(strerror(ENOMEM)); render(); return; }
        put(current()->node,condition_types[index],children); auto_json_remove(current()->node,condition_types[previous]);
        changed(); render(); return;
    }
    if(current()->page==ACTION&&((previous==AUTO_VOLUME&&index==AUTO_FADE_VOLUME)||(previous==AUTO_FADE_VOLUME&&index==AUTO_VOLUME)
        ||(previous==AUTO_PARAMETER&&index==AUTO_FADE_PARAMETER)||(previous==AUTO_FADE_PARAMETER&&index==AUTO_PARAMETER))) {
        J *action=current()->node; put(action,"type",auto_json_string(action_types[index]));
        if(index==AUTO_FADE_VOLUME||index==AUTO_FADE_PARAMETER) { if(number(action,"duration_ms",0)<20) put(action,"duration_ms",auto_json_number(1000)); }
        else { auto_json_remove(action,"duration_ms"); auto_json_remove(action,"curve"); }
        changed(); render(); return;
    }
    if(current()->page==CONDITION && index<3) {
        unsigned levels=0; for(unsigned i=0;i<depth;i++) levels+=stack[i].page==CONDITION;
        if(levels>=9) { tui_notice_error(tr("Condition nesting limit reached")); render(); return; }
    }
    request_confirmation("Replace this type and reset its fields/children?",replace_kind_confirmed);
}
static void pick_trigger(unsigned kind) {
    J *rule=current()->node; auto_json_remove(rule,"trigger");
    if(kind!=TRIGGER_CONDITION) {
        J *trigger=auto_json_new(AJ_OBJECT);
        if(kind==TRIGGER_OSC) put(trigger,"osc",auto_json_string("/controller/value"));
        else if(kind==TRIGGER_INTERVAL) put(trigger,"interval_ms",auto_json_number(1000));
        else { J *midi=auto_json_new(AJ_OBJECT); put(midi,"type",auto_json_string("cc")); put(midi,"channel",auto_json_number(1)); put(midi,"number",auto_json_number(7)); put(midi,"edge",auto_json_string("press")); put(trigger,"midi",midi); }
        put(rule,"trigger",trigger); put(rule,"on_start",auto_json_boolean(false));
    } else if(!get(rule,"when")) put(rule,"when",condition_new(10));
    mode=NORMAL; changed(); render();
}
static void pop(void) {
    if(current()->owned) auto_json_free(current()->node);
    depth--; render();
}
static void delete_confirmed(void) {
    struct frame f=*current(); auto_json_delete(f.owner,f.index); changed(); pop();
}
static void duplicate(void) {
    struct frame *f=current(); unsigned limit=f->page==RULE?AUTOMATION_RULE_LIMIT:AUTOMATION_ACTION_LIMIT;
    if(f->owner->count>=limit) { tui_notice_error(tr("List limit reached")); return; }
    J *copy=auto_json_clone(f->node); if(!copy) { tui_notice_error(strerror(ENOMEM)); return; }
    if(f->page==RULE) { char name[49]; next_name(name,"copy"); put(copy,"name",auto_json_string(name)); put(copy,"enabled",auto_json_boolean(false)); }
    if(auto_json_append(f->owner,copy)<0) { tui_notice_error(strerror(ENOMEM)); return; }
    f->node=copy; f->index=f->owner->count-1; changed(); render();
}
bool automation_editor_active(void) { return doc!=NULL; }
void automation_editor_cancel(void) {
    learning_stop(); free(learn_reply); learn_reply=NULL; learn_target=NULL;
    for(unsigned i=0;i<depth;i++) if(stack[i].owned) auto_json_free(stack[i].node);
    automation_document_free(doc); doc=NULL; depth=0; mode=NORMAL; quitting=false; shown_mode=-1;
}
static void close_editor(void) {
    bool quit=quitting; automation_editor_cancel(); tui_bind_cancel_selection((union tui_bind_data){0});
    if(quit) tui_bind_quit((union tui_bind_data){0});
    else tui_bind_manage_automation((union tui_bind_data){0});
}
void automation_editor_request_quit(void) {
    if(!doc) return;
    tui_input_close(); tui_number_close(); learning_stop(); quitting=true;
    if(dirty) request_confirmation("Discard changes and quit?",close_editor);
    else close_editor();
}
static void reload_confirmed(void) {
    struct automation_document *next=NULL; char error[256]={0};
    int result=automation_document_open(&next,error,sizeof(error));
    if(result<0) { tui_notice_error(*error?tr(error):strerror(-result)); return; }
    for(unsigned i=0;i<depth;i++) if(stack[i].owned) auto_json_free(stack[i].node);
    automation_document_free(doc); doc=next; depth=1; stack[0]=(struct frame){.page=CONFIG,.node=doc->root};
    dirty=false; validation[0]=0; shown_mode=-1; render();
}
void automation_editor_back(void) {
    if(!doc) return;
    if(mode!=NORMAL) { if(mode==LEARNING) learning_stop(); mode=NORMAL; quitting=false; adding_action=false; render(); return; }
    if(depth>1) { pop(); return; }
    if(dirty) request_confirmation("Discard unsaved automation changes?",close_editor);
    else close_editor();
}
static void open_row(struct row row) {
    J *j=NULL; J *owner=row.node;
    if(row.page==RULE||row.page==ACTION||(row.page==CONDITION&&!row.key)) j=owner->items[row.index];
    else if(row.page==TRIGGER) j=owner;
    else if(row.page==OSC||row.page==MIDI) {
        j=get(owner,row.key)?auto_json_clone(get(owner,row.key)):auto_json_new(AJ_OBJECT);
        if(!j) { tui_notice_error(strerror(ENOMEM)); return; }
        if(row.page==OSC) { if(!get(j,"bind")) put(j,"bind",auto_json_string("127.0.0.1")); if(!get(j,"port")) put(j,"port",auto_json_number(0)); }
        push(row.page,j,owner,row.key,row.index); current()->owned=true; return;
    } else if(row.page==CONDITION) j=get(owner,row.key);
    else j=ensure(owner,row.key,row.page==RULES||row.page==ACTIONS||row.page==CONDITIONS?AJ_ARRAY:AJ_OBJECT);
    push(row.page,j,owner,row.key,row.index);
}
static void select_row(struct tui_menu *menu,struct tui_menu_item *pick) {
    unsigned index=pick->data.uint; if(index>=count) return;
    if(mode==LEARNING) {
        if(streq(learn_state,"captured")) { if(index==0) learned_apply(); else if(index==1) { mode=NORMAL; learning_start(); render(); } else if(index==2) automation_editor_back(); }
        else if(index==0) automation_editor_back();
        return;
    }
    if(mode==CONFIRM) { mode=NORMAL; if(index==1) confirmed(); else quitting=false; if(doc) render(); return; }
    if(mode==CHOICES) { if(index>=n_choices) automation_editor_back(); else choice_apply(index); return; }
    current()->selected=menu->selected; struct row row=rows[index]; struct frame *f=current();
    switch(row.op) {
    case FIELD: edit_field(row); break;
    case OPEN: open_row(row); break;
    case SAVE: {
        validation[0]=0; int result=automation_document_save(doc,validation,sizeof(validation));
        if(result<0) tui_notice_error(*validation?tr(validation):strerror(-result));
        else { dirty=false; tui_notice(tr("Automation configuration saved; running engine reloads it")); }
        render(); break;
    }
    case ADD_RULE: add_rule(); break;
    case ADD_ACTION: {
        if(f->node->count>=AUTOMATION_ACTION_LIMIT) { tui_notice_error(tr("Maximum 8 actions per sequence")); break; }
        if(streq(f->key,"otherwise")&&trigger_kind(editing_rule())!=TRIGGER_CONDITION) { tui_notice_error(tr("Otherwise actions require a condition trigger")); break; }
        adding_action=true; choices_open("Add action",action_types,action_names,10,pick_kind); break;
    }
    case ADD_CONDITION: {
        unsigned levels=0; for(unsigned i=0;i<depth;i++) levels+=stack[i].page==CONDITION;
        if(levels>=9) { tui_notice_error(tr("Condition nesting limit reached")); break; }
        if(f->page==CONDITIONS) {
            if(f->node->count>=16) { tui_notice_error(tr("Maximum 16 children per condition")); break; }
            J *child=condition_new(10); if(auto_json_append(f->node,child)<0) { tui_notice_error(strerror(ENOMEM)); break; }
            changed(); push(CONDITION,child,f->node,NULL,f->node->count-1);
        } else { f->node=condition_new(10); put(f->owner,f->key,f->node); changed(); render(); }
        break;
    }
    case CONDITION_KIND: adding_action=false; choices_open("Condition type",condition_types,condition_names,11,pick_kind); break;
    case ACTION_KIND: adding_action=false; choices_open("Action type",action_types,action_names,10,pick_kind); break;
    case TRIGGER_KIND: choices_open("Trigger type",trigger_names,NULL,4,pick_trigger); break;
    case CLEAR_GATE: auto_json_remove(f->owner,f->key); changed(); pop(); break;
    case DUPLICATE: duplicate(); break;
    case DELETE:
        if(f->page==CONDITION&&f->owner->count<=1) { tui_notice_error(tr("Keep at least one child condition")); break; }
        request_confirmation("Delete this item from the draft?",delete_confirmed); break;
    case MOVE_UP: case MOVE_DOWN: {
        unsigned next=row.op==MOVE_UP?f->index-1:f->index+1;
        if(next<f->owner->count) { J *other=f->owner->items[next]; f->owner->items[next]=f->node; f->owner->items[f->index]=other; f->index=next; stack[depth-2].selected=next+1; changed(); render(); }
        break;
    }
    case RELOAD: if(dirty) request_confirmation("Reload configuration and discard this draft?",reload_confirmed); else reload_confirmed(); break;
    case DISCARD: case BACK: automation_editor_back(); break;
    case LEARN: learning_start(); break;
    }
}
void automation_editor_open(const char *target,const char *rule_name) {
    struct automation_document *next=NULL; char error[256]={0};
    int result=automation_document_open(&next,error,sizeof(error));
    if(result<0) { tui_notice_error(*error?tr(error):strerror(-result)); return; }
    tui_bind_cancel_selection((union tui_bind_data){0}); doc=next;
    snprintf(focus,sizeof(focus),"%s",target ?: ""); dirty=false; quitting=false; mode=NORMAL; validation[0]=0;
    depth=1; stack[0]=(struct frame){.page=CONFIG,.node=doc->root}; shown_mode=-1;
    tui.menu=tui_menu_create(ROW_LIMIT); tui.menu->callback=select_row; tui.menu_active=true;
    if(rule_name&&*rule_name) {
        J *rules=get(doc->root,"rules"); stack[depth++]=(struct frame){.page=RULES,.node=rules,.owner=doc->root,.key="rules"};
        for(unsigned i=0;i<rules->count;i++) if(streq(rule_name,text(rules->items[i],"name",""))) { stack[depth++]=(struct frame){.page=RULE,.node=rules->items[i],.owner=rules,.index=i}; break; }
    }
    render();
}
void automation_editor_refresh(void) { if(doc) render(); }
bool automation_editor_poll(void) {
    if(!doc||diagnostics_now_ns()-last<250000000ull) return false;
    last=diagnostics_now_ns(); if(mode==LEARNING) learning_poll(); render(); return true;
}
bool automation_editor_key(wint_t key) {
    if(!doc) return false;
    const struct tui_bind *bind=map_get(&config.binds,key);
    if(key==27||(bind&&(bind->func==tui_bind_cancel_selection||bind->func==tui_bind_quit_or_cancel_selection))) { automation_editor_back(); return true; }
    if(bind&&bind->func==tui_bind_quit) {
        automation_editor_request_quit(); return true;
    }
    /* Keep main-view tool bindings from replacing a menu that owns a draft. */
    if(bind&&bind->func!=tui_bind_change_focus&&bind->func!=tui_bind_focus_first
        &&bind->func!=tui_bind_focus_last&&bind->func!=tui_bind_confirm_selection
        &&bind->func!=tui_bind_show_help&&bind->func!=tui_bind_show_details
        &&bind->func!=tui_bind_show_notices&&bind->func!=tui_bind_toggle_language) return true;
    return false;
}
