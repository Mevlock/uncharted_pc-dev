/* System services for an offline, single-user console:
 *   - one local user (id 1) who is logged in but not signed in to PSN;
 *   - network cable unplugged: NetCtl disconnected, sockets unavailable;
 *   - common dialogs complete immediately (no UI is drawn yet);
 *   - the whole package is installed (PlayGo reports every chunk local).
 * Every entry here is an explicit contract; unknown functions still stop. */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/bbgpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#define USER_ID 1
#define ORBIS_OK 0
#define USER_INVALID_ARGUMENT ((int32_t)0x80960005)
#define USER_NO_EVENT ((int32_t)0x80960007)
#define SYSTEM_NO_EVENT ((int32_t)0x80A10004)
#define SYSTEM_PARAMETER ((int32_t)0x80A10003)
#define NET_CTL_NOT_CONNECTED ((int32_t)0x80412108)
#define NET_CTL_INVALID_ADDR ((int32_t)0x80412107)
#define NP_SIGNED_OUT ((int32_t)0x80550006)
#define NP_INVALID_ARGUMENT ((int32_t)0x80550003)
#define NET_ENETUNREACH ((int32_t)0x80410133)
#define NET_EINVAL ((int32_t)0x80410116)
#define HTTP_NETWORK ((int32_t)0x80431063)
#define DIALOG_NOT_INITIALIZED ((int32_t)0x80B80003)
#define PLAYGO_BAD_HANDLE ((int32_t)0x80B20009)
#define PLAYGO_BAD_POINTER ((int32_t)0x80B2000A)
#define PLAYGO_BAD_SIZE ((int32_t)0x80B2000B)
#define PLAYGO_BAD_CHUNK ((int32_t)0x80B2000C)
#define AUDIO_IN_NOT_OPENED ((int32_t)0x80260109)

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int next_id=1;
static int new_id(void) { pthread_mutex_lock(&lock); int id=next_id++; pthread_mutex_unlock(&lock); return id; }
static void note(const char *what) { printf("Runtime: %s\n",what); }

/* ---- UserService ---- */
static int login_event_pending=1;
static ABI int32_t user_initialize(const void *params) { (void)params; note("UserService initialized (user 1 logged in)"); return 0; }
static ABI int32_t user_terminate(void) { return 0; }
static ABI int32_t user_initial(int32_t *id) { if (!id) return USER_INVALID_ARGUMENT; *id=USER_ID; return 0; }
static ABI int32_t user_list(int32_t *ids) {
    if (!ids) return USER_INVALID_ARGUMENT;
    ids[0]=USER_ID; ids[1]=ids[2]=ids[3]=-1; return 0;
}
static ABI int32_t user_name(int32_t id,char *name,uint64_t size) {
    if (id!=USER_ID || !name) return USER_INVALID_ARGUMENT;
    const char *value=getenv("BB_USER_NAME") ? getenv("BB_USER_NAME") : "Hunter";
    if (strlen(value)+1>size) return (int32_t)0x8096000a; /* BUFFER_TOO_SHORT */
    strcpy(name,value); return 0;
}
static ABI int32_t user_event(int32_t *event) {
    if (!event) return USER_INVALID_ARGUMENT;
    pthread_mutex_lock(&lock);
    int pending=login_event_pending; login_event_pending=0;
    pthread_mutex_unlock(&lock);
    if (!pending) return USER_NO_EVENT;
    event[0]=0; event[1]=USER_ID; /* LOGIN */
    return 0;
}

/* ---- SystemService ---- */
static int language(void) { const char *v=getenv("BB_LANGUAGE"); return v ? atoi(v) : 1; }
static ABI int32_t system_param(int32_t id,int32_t *value) {
    if (!value) return SYSTEM_PARAMETER;
    switch (id) {
    case 1: *value=language(); break;           /* language (1 = English US, 8 = Russian) */
    case 2: *value=1; break;                    /* date format DD/MM/YYYY */
    case 3: *value=1; break;                    /* 24-hour clock */
#ifdef _WIN32
    case 4: *value=(int32_t)(compat_utc_offset(time(NULL))/60); break;
#else
    case 4: { time_t now=time(NULL); struct tm t; localtime_r(&now,&t); *value=(int32_t)(t.tm_gmtoff/60); break; }
#endif
    case 5: *value=0; break;                    /* summer time */
    case 7: *value=0; break;                    /* parental level off */
    case 1000: *value=1; break;                 /* enter button = cross */
    default: fprintf(stderr,"STOP: unsupported system parameter %d\n",id); runtime_quit(21);
    }
    return 0;
}
static ABI int32_t system_status(unsigned char *status) {
    if (!status) return SYSTEM_PARAMETER;
    memset(status,0,12); /* event_num=0, no overlay, foreground, normal CPU mode */
    return 0;
}
static ABI int32_t system_event(void *event) { (void)event; return SYSTEM_NO_EVENT; }
static ABI int32_t hide_splash(void) { note("SystemService: splash screen hidden"); return 0; }
/* The game replaces itself with another executable of its package (the collection menu
 * starting another game). The request is written to BB_LOADEXEC_FILE (guest path, then one
 * argument per line) and the process ends with RUNTIME_LOADEXEC_EXIT; run.py starts it. */
#define RUNTIME_LOADEXEC_EXIT 101
static ABI int32_t load_exec(const char *path, char *const *argv) {
    if (!path) return SYSTEM_PARAMETER;
    printf("Runtime: SystemService: load executable %s",path);
    for (int i=0;argv && argv[i] && i<32;++i) printf(" \"%s\"",argv[i]);
    putchar('\n');
    const char *file=getenv("BB_LOADEXEC_FILE");
    FILE *f=file && *file ? fopen(file,"wb") : NULL;
    if (!f) { fputs("STOP: sceSystemServiceLoadExec needs BB_LOADEXEC_FILE (run.py sets it)\n",stderr); runtime_quit(21); }
    fprintf(f,"%s\n",path);
    for (int i=0;argv && argv[i] && i<32;++i) fprintf(f,"%s\n",argv[i]);
    fclose(f);
    fflush(NULL);
#ifdef _WIN32
    /* The next game's window may take the focus from this one (else Windows opens it behind and
     * it gets no input until clicked). */
    AllowSetForegroundWindow(ASFW_ANY);
#endif
    runtime_quit(RUNTIME_LOADEXEC_EXIT);
}
static ABI int32_t launch_browser(void) { note("SystemService: web browser request ignored (offline)"); return 0; }

/* ---- NetCtl / Net / Http / Ssl: no network ---- */
static int32_t net_errno;
static ABI int32_t net_init(void) { return 0; }
static ABI int32_t net_term(void) { return 0; }
static ABI int32_t *net_errno_loc(void) { return &net_errno; }
static ABI int32_t net_pool_create(const char *name,int size,int flags) { (void)name; (void)size; (void)flags; return new_id(); }
static ABI int32_t net_pool_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_unreachable(void) { net_errno=51; return NET_ENETUNREACH; }
static ABI int32_t net_epoll_create(const char *name,int flags) { (void)name; (void)flags; return new_id(); }
static ABI int32_t net_epoll_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_resolver_create(const char *name,int pool,int flags) { (void)name; (void)pool; (void)flags; return new_id(); }
static ABI int32_t net_resolver_destroy(int id) { (void)id; return 0; }
static ABI uint16_t net_htons(uint16_t v) { return htons(v); }
static ABI uint16_t net_ntohs(uint16_t v) { return ntohs(v); }
static ABI uint32_t net_htonl(uint32_t v) { return htonl(v); }
static ABI uint32_t net_ntohl(uint32_t v) { return ntohl(v); }
static ABI int32_t net_pton(int af,const char *src,void *dst) {
    if (af!=2) { net_errno=47; return NET_EINVAL; }
    return inet_pton(AF_INET,src,dst);
}
static ABI const char *net_ntop(int af,const void *src,char *dst,uint32_t size) {
    if (af!=2) { net_errno=47; return NULL; }
    return inet_ntop(AF_INET,src,dst,size);
}
static ABI int32_t netctl_state(int32_t *state) { if (!state) return NET_CTL_INVALID_ADDR; *state=0; return 0; }
static ABI int32_t netctl_info(int code,void *info) { (void)code; (void)info; return NET_CTL_NOT_CONNECTED; }
static ABI int32_t netctl_register(void *cb,void *arg,int32_t *cid) { (void)cb; (void)arg; if (!cid) return NET_CTL_INVALID_ADDR; *cid=new_id(); return 0; }
static ABI int32_t netctl_check(void) { return 0; }
static ABI int32_t netctl_unregister(int cid) { (void)cid; return 0; }
static ABI int32_t netctl_nat(uint32_t *info) {
    if (!info) return NET_CTL_INVALID_ADDR;
    info[1]=0; info[2]=3; info[3]=0; /* stun failed, NAT type 3, no mapped address */
    return 0;
}
static ABI int32_t lib_init_id(void) { return new_id(); }
static ABI int32_t ok_void(void) { return 0; }
static ABI int32_t http_fail(void) { return HTTP_NETWORK; }
/* Objects are created so setup code proceeds; any transfer fails as unplugged. */
static ABI int32_t http_object(void) { return new_id(); }
static ABI int32_t http_epoll(int32_t ctx,void **handle) {
    (void)ctx;
    if (!handle) return (int32_t)0x80431077; /* HTTP INVALID_VALUE */
    *handle=(void *)(uintptr_t)(0x100+new_id()); return 0;
}
static ABI int32_t http_wait(void *handle,void *events,int32_t max,int64_t timeout) {
    (void)handle; (void)events; (void)max;
#ifdef _WIN32
    if (timeout>0) compat_sleep_ns((uint64_t)timeout*1000);
#else
    if (timeout>0) { struct timespec t={timeout/1000000,(timeout%1000000)*1000}; nanosleep(&t,NULL); }
#endif
    return 0; /* no events: nothing is in flight */
}

/* ---- NP (PSN): signed out ---- */
/* bbport diagnosis: BB_NP_TRACE=1 prints each NP call (up to 400) with the game address it returns to, as an
 * offset in the game's image: which code asks, and when (the friends-stats notice after Continue / New Game). */
static void np_trace(const char *what,const void *ret) {
    static int on=-1, lines;
    if (on<0) { const char *e=getenv("BB_NP_TRACE"); on=e && e[0]=='1'; }
    if (!on || lines>=400) return;
    ++lines;
    const uintptr_t base=runtime_image_base(), at=(uintptr_t)ret;
    printf("NP trace: %s from %#llx\n",what,(unsigned long long)(at>=base && at-base<runtime_image_size() ? at-base : at));
    fflush(stdout);
}
#define NP_TRACE(what) np_trace(what,__builtin_return_address(0))
static ABI int32_t np_state(int32_t user,int32_t *state) {
    NP_TRACE("GetState");
    if (!state) return NP_INVALID_ARGUMENT;
    (void)user; *state=1; /* SIGNED_OUT */
    return 0;
}
__attribute__((unused)) static ABI int32_t np_signed_out(void) { NP_TRACE("signed-out answer"); return NP_SIGNED_OUT; }
/* One stub per NP function answered "signed out", so the trace names the call. */
#define NP_SIGNED_OUT_STUB(name) static ABI int32_t np_so_##name(void) { NP_TRACE(#name); return NP_SIGNED_OUT; }
NP_SIGNED_OUT_STUB(sceNpAuthGetAuthorizationCode)
NP_SIGNED_OUT_STUB(sceNpCheckNpAvailability)
NP_SIGNED_OUT_STUB(sceNpCheckPlus)
NP_SIGNED_OUT_STUB(sceNpGetGamePresenceStatus)
/* BB_OFFLINE_NPID=1: the player's NP ID / online ID are a local one ("Player") instead of "signed out". The games ask
 * for the NP ID once after Continue / New Game and, without one, stop on a "friends' stats are not available" notice
 * (found with BB_NP_TRACE, 2026-10-29). Sign-in state stays signed out: nothing goes online. SceNpOnlineId: 16
 * characters, terminator, 3 pad bytes; SceNpId: the online ID then 16 opaque bytes (36 bytes). */
static int offline_npid(void) {
    /* (the option's value when the game asks: it can change in the in-game menu, gpu/shim/bbport_live.h) */
    return bbgpu_offline_npid();
}
static ABI int32_t np_get_npid(int32_t user,void *npid) {
    NP_TRACE("sceNpGetNpId");
    (void)user;
    if (!offline_npid()) return NP_SIGNED_OUT;
    if (!npid) return NP_INVALID_ARGUMENT;
    memset(npid,0,36); memcpy(npid,"Player",6);
    return 0;
}
static ABI int32_t np_get_online_id(int32_t user,void *online_id) {
    NP_TRACE("sceNpGetOnlineId");
    (void)user;
    if (!offline_npid()) return NP_SIGNED_OUT;
    if (!online_id) return NP_INVALID_ARGUMENT;
    memset(online_id,0,20); memcpy(online_id,"Player",6);
    return 0;
}
NP_SIGNED_OUT_STUB(sceNpGetParentalControlInfo)
NP_SIGNED_OUT_STUB(sceNpLookupNpId)
NP_SIGNED_OUT_STUB(sceNpMatching2ContextStart)
NP_SIGNED_OUT_STUB(sceNpMatching2CreateContext)
NP_SIGNED_OUT_STUB(sceNpMatching2CreateJoinRoom)
NP_SIGNED_OUT_STUB(sceNpMatching2GetLobbyInfoList)
NP_SIGNED_OUT_STUB(sceNpMatching2GetServerId)
NP_SIGNED_OUT_STUB(sceNpMatching2GetWorldInfoList)
NP_SIGNED_OUT_STUB(sceNpMatching2GrantRoomOwner)
NP_SIGNED_OUT_STUB(sceNpMatching2JoinLobby)
NP_SIGNED_OUT_STUB(sceNpMatching2JoinRoom)
NP_SIGNED_OUT_STUB(sceNpMatching2KickoutRoomMember)
NP_SIGNED_OUT_STUB(sceNpMatching2LeaveLobby)
NP_SIGNED_OUT_STUB(sceNpMatching2LeaveRoom)
NP_SIGNED_OUT_STUB(sceNpMatching2SearchRoom)
NP_SIGNED_OUT_STUB(sceNpMatching2SetRoomDataExternal)
NP_SIGNED_OUT_STUB(sceNpMatching2SetRoomDataInternal)
NP_SIGNED_OUT_STUB(sceNpMatching2SetRoomMemberDataInternal)
NP_SIGNED_OUT_STUB(sceNpMatching2SignalingGetConnectionStatus)
NP_SIGNED_OUT_STUB(sceNpMatching2SignalingGetPingInfo)
NP_SIGNED_OUT_STUB(sceNpScoreCensorComment)
NP_SIGNED_OUT_STUB(sceNpScoreGetBoardInfo)
NP_SIGNED_OUT_STUB(sceNpScoreGetGameData)
NP_SIGNED_OUT_STUB(sceNpScoreGetRankingByNpIdPcId)
NP_SIGNED_OUT_STUB(sceNpScoreGetRankingByRange)
NP_SIGNED_OUT_STUB(sceNpScoreRecordGameData)
NP_SIGNED_OUT_STUB(sceNpScoreRecordScore)
NP_SIGNED_OUT_STUB(sceNpScoreSanitizeComment)
NP_SIGNED_OUT_STUB(sceNpSignalingActivateConnection)
NP_SIGNED_OUT_STUB(sceNpSignalingCreateContext)
NP_SIGNED_OUT_STUB(sceNpSignalingGetConnectionStatus)
NP_SIGNED_OUT_STUB(sceNpWebApiCreateContext)
NP_SIGNED_OUT_STUB(sceNpWebApiCreatePushEventFilter)
NP_SIGNED_OUT_STUB(sceNpWebApiCreateRequest)
NP_SIGNED_OUT_STUB(sceNpWebApiGetHttpResponseHeaderValue)
NP_SIGNED_OUT_STUB(sceNpWebApiGetHttpResponseHeaderValueLength)
NP_SIGNED_OUT_STUB(sceNpWebApiGetHttpStatusCode)
NP_SIGNED_OUT_STUB(sceNpWebApiReadData)
NP_SIGNED_OUT_STUB(sceNpWebApiRegisterPushEventCallback)
NP_SIGNED_OUT_STUB(sceNpWebApiSendRequest)
NP_SIGNED_OUT_STUB(sceNpWebApiUtilityParseNpId)
static ABI int32_t np_register(void *cb,void *arg) { NP_TRACE("register"); (void)cb; (void)arg; return new_id(); }
static ABI void np_register_void(void *cb,void *arg) { NP_TRACE("register (void)"); (void)cb; (void)arg; }
static ABI int32_t np_request(const void *param) { NP_TRACE("request"); (void)param; return new_id(); }
static ABI int32_t np_request_ctx(int32_t ctx,const void *param) { NP_TRACE("request (ctx)"); (void)ctx; (void)param; return new_id(); }
static ABI int32_t np_poll(int32_t request,int32_t *result) { NP_TRACE("poll"); (void)request; if (result) *result=NP_SIGNED_OUT; return 0; }
static ABI int32_t np_compare(const void *a,const void *b) {
    if (!a || !b) return NP_INVALID_ARGUMENT;
    return memcmp(a,b,16) ? (int32_t)0x80550609 : 0; /* NP_UTIL NOT_MATCH */
}

/* ---- Voice chat: ports exist, carry no audio ---- */
static ABI int32_t voice_port(void *param,uint32_t *port) { (void)param; if (!port) return (int32_t)0x8029000b; *port=(uint32_t)new_id(); return 0; }
static ABI int32_t voice_read(uint32_t port,void *data,uint32_t *size) { (void)port; (void)data; if (size) *size=0; return 0; }
static ABI int32_t voice_write(uint32_t port,const void *data,uint32_t *size) { (void)port; (void)data; (void)size; return 0; }
static ABI int32_t voice_info(uint32_t port,uint32_t *info) {
    (void)port;
    if (!info) return (int32_t)0x8029000b;
    memset(info,0,40); /* type, state=unconnected, no bytes available */
    return 0;
}

/* ---- Common dialogs: nothing is displayed; an opened dialog finishes. ---- */
typedef struct { const char *name; int initialized, status; } Dialog;
static Dialog dialogs[]={{"CommonDialog",0,0},{"MsgDialog",0,0},{"SaveDataDialog",0,0},
                         {"NpProfileDialog",0,0},{"NpCommerceDialog",0,0},{"ImeDialog",0,0},
                         {"ErrorDialog",0,0},{"InvitationDialog",0,0}};
static int common_initialized __attribute__((unused));
static ABI int32_t common_init(void) { common_initialized=1; return 0; }
static int32_t dialog_init(int i) {
    if (dialogs[i].initialized) return (int32_t)0x80B80004;
    dialogs[i].initialized=1; dialogs[i].status=1; return 0;
}
static int32_t dialog_open(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s opened; completed immediately (no dialog UI yet)\n",dialogs[i].name);
    dialogs[i].status=3; return 0;
}
static int32_t dialog_status(int i) { return dialogs[i].status; }
static int32_t dialog_term(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    dialogs[i].initialized=0; dialogs[i].status=0; return 0;
}
#define DIALOG(tag,i) \
    static ABI int32_t tag##_init(void) { return dialog_init(i); } \
    static ABI int32_t tag##_open(const void *p) { (void)p; return dialog_open(i); } \
    static ABI int32_t tag##_status(void) { return dialog_status(i); } \
    static ABI int32_t tag##_term(void) { return dialog_term(i); }
DIALOG(msg,1) DIALOG(profile,3) DIALOG(commerce,4)
/* SaveDataDialog. Dialogs that only wait (progress bar, a message without buttons, the
 * "progress" system message) stay running until the game closes them, as on the console;
 * the others are answered OK/Yes when the game next asks for the status.
 * OrbisSaveDataDialogParam: BaseParam(48), size, mode, dispType, pad, animParam, items,
 * userMsgParam, sysMsgParam, errorCodeParam, progressBarParam, userData, optionParam. */
enum { SAVE_LIST=1, SAVE_USER_MSG=2, SAVE_SYSTEM_MSG=3, SAVE_ERROR_CODE=4, SAVE_PROGRESS_BAR=5 };
#define SAVE_PARAM_SIZE 1328 /* OrbisSaveDataParam */
/* button: the answer to a Yes/No message (1 Yes, 2 No). confirming: the overwrite question shown in the overlay. */
static struct { uint32_t mode; int waits, pick, button, confirming; void *user_data; char dir[32]; unsigned char param[SAVE_PARAM_SIZE]; } save_dialog;
/* List mode: SaveDialogItems {userId, pad, titleId*, dirName*, dirNameNum, pad, newItem*,
 * focusPos, pad, focusPosDirName*, ...}; dispType 1 save, 2 load, 3 delete. focusPos 0 list head (the new
 * save entry comes first), 1 list tail, 2 first slot, 3 last slot, 4 latest, 5 oldest, 6 named.
 * pick: 1 existing slot, 0 the new save entry (empty name: the game names it), -1 cancelled.
 * The save list (ported from BilalReloaded's port, PR #349 by the-best-is-best; GPL-2.0-or-later): the overlay
 * shows the list (New save first when offered, then the saves that exist, with their pictures) and the dialog
 * runs until the player picks one, cancels, or deletes one (moved to savedata-deleted; the list shows again).
 * BB_SAVE_LIST=0, scripted runs (BB_PAD_FILE, unless BB_SAVE_LIST=1) or no window: the entry the dialog focuses
 * is taken at once, as when the player confirms at once (the port's behaviour before). */
#define SAVE_LIST_MAX 32
/* The overlay's save slots (gpu/shim/bbport_saves.cpp) join a load list that offers the game's campaign save
 * (SAVEDATA0<game>0, the save Continue loads): the list is then that save, slots 1-5 and "Undo last load".
 * Picking a slot puts it back as the campaign save before the game opens it (the save it replaces becomes the
 * undo), so the game loads it with no restart. Index as in BbSaves (0-4 slots, 5 before
 * the last load, 6 story save). */
#define SAVE_LIST_SLOTS 20
#define SAVE_UNDO 200                /* the games kept before they were saved over (bbport_saves.cpp): SAVE_UNDO + n */
#define SAVE_UNDO_KEPT 3             /* (bbport_saves.cpp UndoKept) */
int bbport_saves_keep_before_overwrite(const char *dir);
void bbport_saves_fresh_start(const char *dir);
int bbport_saves_undo_name(int index, char *out, size_t size);
int bbport_saves_game(void);
void bbport_saves_active_name(char *out, size_t size);
int bbport_saves_campaign_digit(const char *dir);
int bbport_saves_list_entry(int index, char *label, size_t label_size, char *picture, size_t picture_size);
int bbport_saves_list_pick(int index);
void bbport_saves_list_cancel(void);
int bbport_saves_trash_undo(int index);
/* runtime_exit_menu.c: the pause menu's Save Game was just picked (taken once). */
int runtime_exit_menu_take_save_request(void);
static struct {
    /* saving: Pause > Save game (the playthrough in play and slots 1-5 for a copy); choosing_game: where the game
     * goes on (Chapter Select, New Game): its playthroughs and New save, as on the console. */
    int choosing, offer_new, count, user, with_slots, saving, choosing_game, slot_count, slots[SAVE_LIST_SLOTS];
    const char *heading;
    char title[16], campaign[16], dirs[SAVE_LIST_MAX][32];
    /* over: the last pick saves over one of the player's games (its Undo copy is taken as the game writes it): the
     * game's "overwrite?" message that follows is the player's to answer. */
    int over;
} save_choice;
static char save_choice_labels[SAVE_LIST_MAX+SAVE_LIST_SLOTS+1][800],
            save_choice_icons[SAVE_LIST_MAX+SAVE_LIST_SLOTS+1][720];
static int save_list_enabled(void) {
    static int on=-1;
    if (on<0) {
        const char *env=getenv("BB_SAVE_LIST"), *pad=getenv("BB_PAD_FILE");
        on=env && *env ? env[0]!='0' : !(pad && *pad);
        printf("Runtime: save list %s\n",on ? "on: the game's save dialog is shown in the overlay"
                                           : "off: the save dialog takes the focused entry (BB_SAVE_LIST=0 or a scripted run)");
    }
    return on;
}
static void save_choice_finish(int entry) {
    save_choice.choosing=0;
    memset(save_dialog.dir,0,sizeof(save_dialog.dir));
    const int dir=entry-save_choice.offer_new, slot=dir-save_choice.count;
    const char (*one)[32]=NULL;
    if (entry<0) save_dialog.pick=-1;
    else if (dir<0) {
        save_dialog.pick=0;
        if (save_choice.saving) bbgpu_thumbnail_by_hand();   /* New save from the pause menu: saved by hand */
    }
    else if (slot>=0) {
        /* Undo: put back when the game opens that save next (bbport_saves_before_mount), so a load the game does not
         * go on with changes nothing. */
        static char undo_dir[32];
        memset(undo_dir,0,sizeof(undo_dir));
        const int kept=slot<save_choice.slot_count ? save_choice.slots[slot]-SAVE_UNDO : -1;
        if (kept>=0 && kept<SAVE_UNDO_KEPT && bbport_saves_undo_name(kept,undo_dir,sizeof(undo_dir)) &&
            bbport_saves_list_pick(SAVE_UNDO+kept)) {
            one=(const char (*)[32])undo_dir;
            printf("Runtime: SaveDataDialog list: Undo picked: %.32s put back when the game opens it\n",undo_dir);
        } else {
            printf("Runtime: SaveDataDialog list: nothing to undo: cancelled\n");
            save_dialog.pick=-1;
        }
    } else {
        one=(const char (*)[32])save_choice.dirs[dir];
        /* Saved by hand (the pause menu's Save game): the save gets a picture of the play (bbport_thumbnail.cpp). */
        if (save_choice.saving) bbgpu_thumbnail_by_hand();
        /* Saving over one of the games (Chapter Select, New Game, or Save game onto another than the one in play):
         * a copy first, for Undo. */
        if ((save_choice.saving || save_choice.choosing_game) && !runtime_checkpoint_practice() &&
            (!save_choice.saving || strncmp(save_choice.dirs[dir],save_choice.campaign,32)))
            save_choice.over=bbport_saves_keep_before_overwrite(save_choice.dirs[dir]);
        /* Chapter Select or New Game over a game: it starts afresh, so it shows the game's icon until it is saved by
         * hand (its old picture stays with its Undo copy). Its first save is written as the title screen or the menu
         * is still shown, and that picture went on it. */
        if (save_choice.choosing_game && !runtime_checkpoint_practice())
            bbport_saves_fresh_start(save_choice.dirs[dir]);
    }
    if (one) {
        save_dialog.pick=runtime_savedata_pick(save_choice.user,save_choice.title,one,1,0,NULL,save_dialog.dir,
                                               save_dialog.param);
        if (save_dialog.pick<0 && save_choice.offer_new) save_dialog.pick=0;
    }
    printf("Runtime: SaveDataDialog list: %s%.32s\n",save_dialog.pick<0 ? "cancelled" : save_dialog.pick ? "chose " : "new save data",
           save_dialog.pick>0 ? save_dialog.dir : "");
    dialogs[2].status=3;
}
/* Shows the list with `focus` (an entry); 0 when there is nothing to show or no window. */
static int save_choice_show(int focus) {
    const char *labels[SAVE_LIST_MAX+SAVE_LIST_SLOTS+1], *icons[SAVE_LIST_MAX+SAVE_LIST_SLOTS+1],
               *sections[SAVE_LIST_MAX+SAVE_LIST_SLOTS+1]={0};
    int n=0;
    if (save_choice.offer_new) {
        snprintf(save_choice_labels[n],sizeof(save_choice_labels[n]),"New save");
        labels[n]=save_choice_labels[n]; icons[n]=NULL; ++n;
    }
    for (int i=0;i<save_choice.count;++i) {
        char *label=save_choice_labels[n];
        runtime_savedata_label(save_choice.user,save_choice.title,save_choice.dirs[i],label,sizeof(save_choice_labels[n]));
        if (save_choice.with_slots || save_choice.choosing_game) {
            /* A playthrough (a campaign save): "Game N", the one in play marked; the game's title (its first line)
             * is the same on every entry and goes. */
            char details[sizeof(save_choice_labels[0])];
            const char *rest=strchr(label,'\n');
            snprintf(details,sizeof(details),"%s",rest ? rest+1 : "");
            const int digit=bbport_saves_campaign_digit(save_choice.dirs[i]);
            const int playing=!strncmp(save_choice.dirs[i],save_choice.campaign,32);
            snprintf(label,sizeof(save_choice_labels[n]),"Game %d%s\n%s",digit+1,
                     playing ? " - the one you are playing" : "",details);
        }
        labels[n]=label;
        icons[n]=runtime_savedata_icon(save_choice.user,save_choice.title,save_choice.dirs[i],save_choice_icons[n],
                                       sizeof(save_choice_icons[n])) ? NULL : save_choice_icons[n];
        ++n;
    }
    /* Load game: Undo, one entry for each game kept before it was saved over, the newest first (re-read each time the
     * list shows). */
    save_choice.slot_count=0;
    for (int kept=0;kept<SAVE_UNDO_KEPT;++kept) {
        if (save_choice.with_slots && !save_choice.saving && !save_choice.choosing_game && !runtime_checkpoint_practice() &&
            bbport_saves_list_entry(SAVE_UNDO+kept,save_choice_labels[n],sizeof(save_choice_labels[n]),
                                    save_choice_icons[n],sizeof(save_choice_icons[n]))) {
            labels[n]=save_choice_labels[n];
            icons[n]=save_choice_icons[n][0] ? save_choice_icons[n] : NULL;
            sections[n]=save_choice.slot_count ? NULL : "Undo";
            save_choice.slots[save_choice.slot_count++]=SAVE_UNDO+kept;
            ++n;
        }
    }
    if (!n) return 0;
    if (focus>=n) focus=n-1;
    if (focus<0) focus=0;
    /* The games can be deleted here, as on the console (Triangle twice; moved to savedata-deleted, not erased), and
     * the Undo copy: not the game in play, which is listed first (save_list) and not deletable. */
    const int first_game=save_choice.offer_new;
    const int playing_first=save_choice.count && !strncmp(save_choice.dirs[0],save_choice.campaign,32);
    const int deletable=first_game+playing_first<n ? first_game+playing_first : -1;
    if (!bbgpu_choice_begin(save_choice.heading,labels,icons,sections,n,focus,deletable))
        return 0;
    printf("Runtime: SaveDataDialog list (%s): %d entries shown (%d save slots)\n",save_choice.heading,n,
           save_choice.slot_count);
    save_choice.choosing=1;
    return 1;
}
static void save_list(const unsigned char *param) {
    uint32_t type; const unsigned char *items;
    memcpy(&type,param+56,4); memcpy(&items,param+72,8);
    save_dialog.pick=-1;
    save_choice.choosing=0;
    memset(save_dialog.dir,0,sizeof(save_dialog.dir));
    if (!items || type==3) return;
    int32_t user; const char *title, *focus; const char (*names)[32]; uint32_t count, focus_pos;
    const void *new_item;
    memcpy(&user,items,4); memcpy(&title,items+8,8); memcpy(&names,items+16,8);
    memcpy(&count,items+24,4); memcpy(&new_item,items+32,8); memcpy(&focus_pos,items+40,4);
    memcpy(&focus,items+48,8);
    int offer_new=type==1 && new_item;
    static const int which[]={0,1,0,1,2,3,4};
    if (focus_pos==0 && offer_new) save_dialog.pick=0;
    else save_dialog.pick=runtime_savedata_pick(user,title,names,count,focus_pos<7 ? which[focus_pos] : 2,
                                                focus,save_dialog.dir,save_dialog.param);
    if (save_dialog.pick<0 && offer_new) save_dialog.pick=0;
    printf("Runtime: SaveDataDialog list (%s, %u slots, focus %u): %s%.32s\n",type==1 ? "save" : "load",count,focus_pos,
           save_dialog.pick<0 ? "nothing to choose, cancelled" : save_dialog.pick ? "focused " : "new save data",
           save_dialog.pick>0 ? save_dialog.dir : "");
    if (!save_list_enabled()) return;
    /* Saves as on the console: each campaign save (SAVEDATA0<game>0 to 9) is a game of its own.
     *   Save game, Chapter Select, New Game ("where to save"): your games and New save. Saving over a game other
     *     than the one in play (and from Chapter Select or New Game, any) keeps a copy of it first, for Undo.
     *   Load game: your games, and Undo when a game was kept before it was saved over.
     * Practice mode (after a checkpoint jump): the same lists (the game saves to and loads its practice copies), no
     * Undo copies. No game yet: the entry the game focuses is taken, no list. */
    const int game_now=bbport_saves_game();
    const int from_pause=type==1 && runtime_exit_menu_take_save_request();
    char playing[16];
    bbport_saves_active_name(playing,sizeof(playing));
    int campaigns=0;
    for (uint32_t i=0;game_now && names && i<count;++i) {
        char name[33]; memcpy(name,names[i],32); name[32]=0;
        if (bbport_saves_campaign_digit(name)>=0 && runtime_savedata_exists(user,title,name)) ++campaigns;
    }
    if (!game_now) return;
    if (type==1 && !campaigns) return;        /* a first game: New save, as focused */
    /* The list, the focused entry selected. */
    memset(&save_choice,0,sizeof(save_choice));
    bbport_saves_list_cancel();   /* an Undo picked in an earlier list the game did not go on with */
    save_choice.saving=from_pause;
    save_choice.choosing_game=type==1 && !from_pause;
    save_choice.user=user;
    snprintf(save_choice.title,sizeof(save_choice.title),"%.9s",title ? title : "");
    save_choice.offer_new=offer_new;
    /* "Save game" only for the pause menu's: its save gets the picture from before the pause (bbgpu.cpp); a
     * Chapter Select or New Game save gets the new chapter's first picture of play instead. */
    save_choice.heading=type==1 ? (from_pause ? "Save game" : "Where to save") : "Load game";
    snprintf(save_choice.campaign,sizeof(save_choice.campaign),"%s",playing);
    save_choice.with_slots=campaigns>0;
    /* The games' entries: their campaign saves. The game's other saves (its profile) are no choice of the player's. */
    int focus_entry=0;
    for (uint32_t i=0;names && i<count && save_choice.count<SAVE_LIST_MAX;++i) {
        char name[33]; memcpy(name,names[i],32); name[32]=0;
        if (bbport_saves_campaign_digit(name)<0) continue;
        if (!name[0] || !runtime_savedata_exists(user,save_choice.title,name)) continue;
        memcpy(save_choice.dirs[save_choice.count++],name,32);
    }
    /* The game in play first (it cannot be deleted: save_choice_show), the others in the game's order. */
    for (int i=1;i<save_choice.count;++i) {
        if (strncmp(save_choice.dirs[i],save_choice.campaign,32)) continue;
        char in_play[32];
        memcpy(in_play,save_choice.dirs[i],32);
        memmove(save_choice.dirs[1],save_choice.dirs[0],(size_t)i*32);
        memcpy(save_choice.dirs[0],in_play,32);
        break;
    }
    for (int i=0;i<save_choice.count;++i)
        if (save_dialog.pick>0 && !strncmp(save_choice.dirs[i],save_dialog.dir,32)) focus_entry=i+offer_new;
    if (!save_choice_show(focus_entry)) {
        printf("Runtime: SaveDataDialog list: %s; the focused entry is taken\n",
               save_choice.count || offer_new ? "no window" : "no saves");
        save_choice.choosing=0;
    }
}
/* Game thread (the dialog's status): the player's answer, once there is one. */
static void save_choice_update(void) {
    if (!save_choice.choosing) return;
    const int choice=bbgpu_choice_poll();
    if (choice==-1) return;
    if (choice<=-3) {
        /* Deleted from the list: a game moves to savedata-deleted, the Undo copy to the backups' deleted folder (never
         * erased); the game in play is not deleted (the list offers no Delete on it). The list shows again. */
        const int entry=-3-choice, dir=entry-save_choice.offer_new, slot=dir-save_choice.count;
        if (dir>=0 && dir<save_choice.count && !strncmp(save_choice.dirs[dir],save_choice.campaign,32)) {
            printf("Runtime: SaveDataDialog list: the game in play is not deleted\n");
        } else if (dir>=0 && dir<save_choice.count &&
                   !runtime_savedata_trash(save_choice.user,save_choice.title,save_choice.dirs[dir])) {
            memmove(save_choice.dirs[dir],save_choice.dirs[dir+1],(size_t)(save_choice.count-dir-1)*32);
            --save_choice.count;
        } else if (slot>=0 && slot<save_choice.slot_count && save_choice.slots[slot]>=SAVE_UNDO) {
            bbport_saves_trash_undo(save_choice.slots[slot]-SAVE_UNDO);
        }
        save_choice.choosing=0;
        if (!save_choice_show(entry)) save_choice_finish(-1);
        return;
    }
    save_choice_finish(choice<0 ? -1 : choice);
}
/* The game's "overwrite?" system message after a pick that saves over one of the player's games: shown in the overlay
 * and answered by the player (it was answered Yes unseen: one wrong press saved over a game). No forgets the pick (no
 * Undo copy is taken, the game's picture stays). 1 shown. */
static int save_confirm_show(void) {
    static const char *const labels[]={"Yes, save over it","No"};
    if (!bbgpu_choice_begin("Save over this game?",labels,NULL,NULL,2,1,-1)) return 0;
    printf("Runtime: SaveDataDialog: the overwrite question shown\n");
    save_dialog.confirming=1;
    return 1;
}
static void save_confirm_update(void) {
    const int choice=bbgpu_choice_poll();
    if (choice==-1) return;
    save_dialog.confirming=0;
    save_dialog.button=choice==0 ? 1 : 2;
    if (choice!=0) bbport_saves_list_cancel();
    printf("Runtime: SaveDataDialog: overwrite %s\n",choice==0 ? "confirmed" : "declined");
    dialogs[2].status=3;
}
static ABI int32_t save_init(void) { return dialog_init(2); }
static ABI int32_t save_term(void) {
    if (save_choice.choosing) { bbgpu_choice_cancel(); save_choice_finish(-1); }
    if (save_dialog.confirming) { bbgpu_choice_cancel(); save_dialog.confirming=0; save_dialog.button=2; }
    return dialog_term(2);
}
static ABI int32_t save_open(const unsigned char *param) {
    if (!dialogs[2].initialized) return DIALOG_NOT_INITIALIZED;
    if (!param) return (int32_t)0x80B80006; /* ARG_NULL */
    uint32_t mode, kind=0, buttons=0;
    const unsigned char *user_msg, *sys_msg;
    void *user_data;
    memcpy(&mode,param+52,4);
    memcpy(&user_msg,param+80,8); memcpy(&sys_msg,param+88,8); memcpy(&user_data,param+112,8);
    if (mode==SAVE_USER_MSG && user_msg) memcpy(&buttons,user_msg,4);   /* OK, YESNO, NONE, OKCANCEL */
    if (mode==SAVE_SYSTEM_MSG && sys_msg) memcpy(&kind,sys_msg,4);      /* NODATA, CONFIRM, OVERWRITE, ... PROGRESS=5 */
    save_dialog.mode=mode; save_dialog.user_data=user_data;
    save_dialog.button=1;
    save_dialog.waits=mode==SAVE_PROGRESS_BAR || (mode==SAVE_USER_MSG && buttons==2) || (mode==SAVE_SYSTEM_MSG && kind==5);
    /* OVERWRITE (3) after a pick that saves over one of the player's games: the player answers it. */
    const int over=save_choice.over;
    if (mode!=SAVE_SYSTEM_MSG || kind!=3) save_choice.over=0;
    if (mode==SAVE_LIST) save_list(param);
    else if (mode==SAVE_SYSTEM_MSG && kind==3 && over && save_list_enabled() && save_confirm_show()) save_choice.over=0;
    else printf("Runtime: SaveDataDialog mode %u (message type %u)%s\n",mode,mode==SAVE_SYSTEM_MSG ? kind : buttons,
           save_dialog.waits ? ": shown until the game closes it" : ": answered OK/Yes");
    dialogs[2].status=2; /* RUNNING */
    return 0;
}
static ABI int32_t save_status(void) {
    if (save_choice.choosing) { save_choice_update(); return dialogs[2].status; }   /* RUNNING until the player answers */
    if (save_dialog.confirming) { save_confirm_update(); return dialogs[2].status; }
    if (dialogs[2].status==2 && !save_dialog.waits) dialogs[2].status=3;
    return dialogs[2].status;
}
static ABI int32_t profile_result(void *result) { if (result) memset(result,0,4); return 0; }
/* Result {mode, result, buttonId, pad, dirName*, param*, userData*}: OK / Yes. The output
 * pointers the game passes in (dirName, param) are left alone. */
static ABI int32_t save_result(unsigned char *result) {
    if (!result) return (int32_t)0x80B80006; /* ARG_NULL */
    if (dialogs[2].status!=3) return (int32_t)0x80B80005; /* NOT_FINISHED */
    int cancelled=save_dialog.mode==SAVE_LIST && save_dialog.pick<0;
    uint32_t outcome=cancelled ? 1 : 0, button=cancelled ? 0 : (uint32_t)save_dialog.button; /* OK / USER_CANCELED; YES 1, NO 2 */
    memcpy(result,&save_dialog.mode,4); memcpy(result+4,&outcome,4); memcpy(result+8,&button,4);
    memcpy(result+32,&save_dialog.user_data,8);
    if (save_dialog.mode==SAVE_LIST && !cancelled) {
        char *dir; unsigned char *out_param;
        memcpy(&dir,result+16,8); memcpy(&out_param,result+24,8);
        if (dir) memcpy(dir,save_dialog.dir,32);
        if (out_param && save_dialog.pick>0) memcpy(out_param,save_dialog.param,SAVE_PARAM_SIZE);
    }
    return 0;
}
static ABI int32_t save_ready(void) { return 1; }
static ABI int32_t save_progress(int32_t target,uint32_t rate) { (void)target; (void)rate; return 0; }
static ABI int32_t save_close(const void *param) {
    (void)param;
    if (save_choice.choosing) { bbgpu_choice_cancel(); save_choice_finish(-1); }   /* the game closed the list */
    if (save_dialog.confirming) { bbgpu_choice_cancel(); save_dialog.confirming=0; save_dialog.button=2; bbport_saves_list_cancel(); }
    if (dialogs[2].status==2) dialogs[2].status=3;
    return 0;
}
/* ErrorDialog param {size, errorCode, userId, reserved}: the code is what the player would see. */
static ABI int32_t error_init(void) { return dialog_init(6); }
static ABI int32_t error_open(const int32_t *param) {
    if (!param) return (int32_t)0x80B80006;
    printf("Runtime: ErrorDialog error code 0x%08x\n",(uint32_t)param[1]);
    return dialog_open(6);
}
static ABI int32_t error_status(void) { return dialog_status(6); }
static ABI int32_t error_term(void) { return dialog_term(6); }
static ABI int32_t invitation_term(void) { dialogs[7].initialized=0; dialogs[7].status=0; return 0; }
/* ImeDialog: text typed on the keyboard into the game window (title bar shows it).
 * OrbisImeDialogParam: user, type, languages(8), enter label, method, filter,
 * option, max length, char16 buffer, position, alignment, placeholder, title. */
typedef struct {
    int32_t user; uint32_t type; uint64_t languages; uint32_t enter_label, input_method;
    void *filter; uint32_t option, max_length; uint16_t *buffer;
    float x, y; uint32_t halign, valign; const uint16_t *placeholder, *title; int8_t reserved[16];
} ImeParam;
static struct { int running, finished, end_status; uint16_t *buffer; uint32_t max_length; } ime;
static size_t utf16_to_utf8(const uint16_t *in, size_t limit, char *out, size_t size) {
    size_t n=0;
    for (size_t i=0; in && i<limit && in[i] && n+4<size; ++i) {
        uint32_t c=in[i];
        if (c>=0xD800 && c<0xDC00 && i+1<limit && in[i+1]>=0xDC00 && in[i+1]<0xE000) { c=0x10000+((c-0xD800)<<10)+(in[i+1]-0xDC00); ++i; }
        if (c<0x80) out[n++]=(char)c;
        else if (c<0x800) { out[n++]=(char)(0xC0|c>>6); out[n++]=(char)(0x80|(c&63)); }
        else if (c<0x10000) { out[n++]=(char)(0xE0|c>>12); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
        else { out[n++]=(char)(0xF0|c>>18); out[n++]=(char)(0x80|((c>>12)&63)); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
    }
    out[n]=0; return n;
}
static void utf8_to_utf16(const char *in, uint16_t *out, uint32_t max) {
    uint32_t n=0;
    for (const unsigned char *p=(const unsigned char *)in; *p && n<max;) {
        uint32_t c; int extra;
        if (*p<0x80) { c=*p; extra=0; } else if ((*p&0xE0)==0xC0) { c=*p&31; extra=1; }
        else if ((*p&0xF0)==0xE0) { c=*p&15; extra=2; } else { c=*p&7; extra=3; }
        ++p;
        for (int k=0;k<extra && (*p&0xC0)==0x80;++k) c=(c<<6)|(*p++&63);
        if (c>=0x10000) { if (n+2>max) break; c-=0x10000; out[n++]=(uint16_t)(0xD800+(c>>10)); out[n++]=(uint16_t)(0xDC00+(c&1023)); }
        else out[n++]=(uint16_t)c;
    }
    out[n<max ? n : max]=0;
}
static void ime_complete(int end_status, const char *text) {
    if (!end_status && ime.buffer && ime.max_length) utf8_to_utf16(text,ime.buffer,ime.max_length);
    ime.end_status=end_status; ime.finished=1; ime.running=0;
    printf("Runtime: ImeDialog %s%s%s\n",end_status ? "cancelled" : "text: ",end_status ? "" : text,"");
}
static ABI int32_t ime_init(const ImeParam *param, const void *extended) {
    (void)extended;
    if (!param || !param->buffer || !param->max_length) return (int32_t)0x80BC0004; /* IME INVALID_ADDRESS */
    if (ime.running) return (int32_t)0x80BC0003;                                  /* BUSY */
    memset(&ime,0,sizeof(ime));
    ime.buffer=param->buffer; ime.max_length=param->max_length; ime.running=1;
    char initial[512], prompt[256];
    utf16_to_utf8(param->buffer,param->max_length,initial,sizeof(initial));
    utf16_to_utf8(param->title,128,prompt,sizeof(prompt));
    const char *preset=getenv("BB_IME_TEXT");
    if (preset) { ime_complete(0,preset); return 0; }
    /* An empty field starts with the player name (launcher) or "Hunter": a controller alone
     * can accept it (the port has no on-screen keyboard). */
    const char *name=getenv("BB_USER_NAME");
    const char *start=initial[0] ? initial : name && *name ? name : "Hunter";
    if (!bbgpu_text_input_begin(start,prompt[0] ? prompt : "Text")) ime_complete(0,start);
    else printf("Runtime: ImeDialog opened: shown on screen; keyboard Enter or Cross accepts, Esc or Circle cancels\n");
    return 0;
}
static ABI int32_t ime_status(void) {
    if (ime.running) {
        char text[512];
        int state=bbgpu_text_input_poll(text,sizeof(text));
        if (state) ime_complete(state==1 ? 0 : 1,text);
    }
    return ime.running ? 1 : ime.finished ? 2 : 0; /* Running / Finished / None */
}
static ABI int32_t ime_result(uint32_t *result) {
    if (!ime.finished) return (int32_t)0x80BC0101; /* DIALOG NOT_FINISHED */
    if (result) *result=(uint32_t)ime.end_status;
    return 0;
}
static ABI int32_t ime_term(void) { memset(&ime,0,sizeof(ime)); return 0; }

/* ---- PlayGo: fully installed package ---- */
static int playgo_handle, playgo_chunks=-1;
static ABI int32_t playgo_init(const void *params) {
    (void)params;
    int fd=(int)runtime_file_open("/app0/sce_sys/playgo-chunk.dat",0,0);
    unsigned char header[12];
    /* Without the package's chunk table (some dumps leave sce_sys/playgo-chunk.dat out), the count
       the Uncharted package lists: 100 (the US, Russian and Spanish tables). A count of 1 reads to the
       games as a stub package ("stub pkg installed with 1 chunks"): U2 then never mounts its art
       gallery's uiextra.psarc and the gallery shows no pictures. */
    playgo_chunks=100;
    if (fd>=0) {
        if (runtime_file_read(fd,header,sizeof(header))==sizeof(header)) playgo_chunks=header[10]|header[11]<<8;
        runtime_file_close(fd);
    }
    printf("Runtime: PlayGo initialized; %d chunks, all installed locally\n",playgo_chunks);
    return 0;
}
static ABI int32_t playgo_open(int32_t *handle,const void *param) {
    (void)param;
    if (!handle) return PLAYGO_BAD_POINTER;
    playgo_handle=1; *handle=1; return 0;
}
static ABI int32_t playgo_chunk_ids(int32_t handle,uint16_t *ids,uint32_t count,uint32_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!out) return PLAYGO_BAD_POINTER;
    if (ids && !count) return PLAYGO_BAD_SIZE;
    if (!ids) { *out=(uint32_t)playgo_chunks; return 0; }
    uint32_t n=count<(uint32_t)playgo_chunks ? count : (uint32_t)playgo_chunks;
    for (uint32_t i=0;i<n;++i) ids[i]=(uint16_t)i;
    *out=n; return 0;
}
static ABI int32_t playgo_locus(int32_t handle,const uint16_t *ids,uint32_t count,int8_t *loci) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !loci) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) {
        if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
        loci[i]=3; /* LocalFast */
    }
    return 0;
}
static ABI int32_t playgo_speed(int32_t handle,int32_t speed) { (void)speed; return handle==playgo_handle && handle ? 0 : PLAYGO_BAD_HANDLE; }
static int playgo_check(int32_t handle) { return handle==playgo_handle && handle; }
static ABI int32_t playgo_get_speed(int32_t handle,int32_t *speed) {
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    if (!speed) return PLAYGO_BAD_POINTER;
    *speed=2; return 0; /* Full */
}
static ABI int32_t playgo_eta(int32_t handle,const uint16_t *ids,uint32_t count,int64_t *eta) {
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    if (!ids || !eta) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    *eta=0; return 0;
}
/* Progress of installed chunks: {progress, total} both equal; sizes are not tracked. */
static ABI int32_t playgo_progress(int32_t handle,const uint16_t *ids,uint32_t count,uint64_t *progress) {
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    if (!ids || !progress) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    progress[0]=progress[1]=(uint64_t)count; return 0;
}
static ABI int32_t playgo_todo(int32_t handle,void *list,uint32_t count,uint32_t *entries) {
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    if (!list || !entries) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    *entries=0; return 0; /* nothing left to install */
}
static ABI int32_t playgo_prefetch(int32_t handle,const uint16_t *ids,uint32_t count,int32_t locus) {
    (void)locus;
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    if (!ids) return PLAYGO_BAD_POINTER;
    return count ? 0 : PLAYGO_BAD_SIZE;
}
static uint64_t playgo_languages=~UINT64_C(0);
static ABI int32_t playgo_get_languages(int32_t handle,uint64_t *mask) {
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    if (!mask) return PLAYGO_BAD_POINTER;
    *mask=playgo_languages; return 0;
}
static ABI int32_t playgo_set_languages(int32_t handle,uint64_t mask) {
    if (!playgo_check(handle)) return PLAYGO_BAD_HANDLE;
    playgo_languages=mask; return 0;
}

/* ---- AppContent add-ons: none installed; download data has room ---- */
#define APP_CONTENT_NOT_FOUND ((int32_t)0x80D90005)
static ABI int32_t addcont_mount(uint32_t label,const void *entitlement,char *mount) {
    (void)label; (void)entitlement; (void)mount; return APP_CONTENT_NOT_FOUND;
}
static ABI int32_t addcont_download(uint32_t label,const void *entitlement) { (void)label; (void)entitlement; return APP_CONTENT_NOT_FOUND; }
static ABI int32_t download_space(const char *mount,uint64_t *kb) {
    (void)mount;
    if (!kb) return (int32_t)0x80D90002; /* PARAMETER */
    *kb=1048576; return 0;
}

static ABI int32_t remoteplay_init(void *pool,uint64_t size) { (void)pool; (void)size; return 0; }

/* ---- DiscMap: the game is fully installed, no disc bitmap exists ---- */
#define DISC_MAP_NO_BITMAP ((int32_t)0x81100004)
static ABI int32_t discmap_on_hdd(const char *path,int64_t offset,int64_t size,int32_t *result) {
    (void)path; (void)offset; (void)size; (void)result; return DISC_MAP_NO_BITMAP;
}
static ABI int32_t discmap_8a82(const char *path,int64_t offset,int64_t size,int32_t *flags,int32_t *r1,int32_t *r2) {
    (void)path; (void)offset; (void)size; (void)flags; (void)r1; (void)r2; return DISC_MAP_NO_BITMAP;
}

/* ---- Devices that are absent: mouse, microphone, voice chat ---- */
/* A mouse port opens but never reports a connected device. */
static ABI int32_t mouse_open(int32_t user,int32_t type,int32_t index,const void *param) { (void)user; (void)type; (void)index; (void)param; return new_id(); }
static ABI int32_t mouse_read(int32_t handle,unsigned char *data,int32_t count) {
    (void)handle;
    if (!data || count<1) return (int32_t)0x80DF0001;
    memset(data,0,40); return 1; /* timestamp 0, connected=false */
}
static ABI int32_t mouse_close(int32_t handle) { (void)handle; return 0; }
static ABI int32_t audio_in_open(void) { return AUDIO_IN_NOT_OPENED; }


static const RuntimeExport exports[]={
    {"sceUserServiceInitialize",user_initialize}, {"sceUserServiceTerminate",user_terminate},
    {"sceUserServiceGetInitialUser",user_initial}, {"sceUserServiceGetLoginUserIdList",user_list},
    {"sceUserServiceGetUserName",user_name}, {"sceUserServiceGetEvent",user_event},
    {"sceSystemServiceParamGetInt",system_param}, {"sceSystemServiceGetStatus",system_status},
    {"sceSystemServiceReceiveEvent",system_event}, {"sceSystemServiceHideSplashScreen",hide_splash},
    {"sceSystemServiceLaunchWebBrowser",launch_browser}, {"sceSystemServiceLoadExec",load_exec},
    {"sceNetInit",net_init}, {"sceNetTerm",net_term}, {"sceNetErrnoLoc",net_errno_loc},
    {"sceNetPoolCreate",net_pool_create}, {"sceNetPoolDestroy",net_pool_destroy},
    {"sceNetEpollCreate",net_epoll_create}, {"sceNetEpollDestroy",net_epoll_destroy},
    {"sceNetResolverCreate",net_resolver_create}, {"sceNetResolverDestroy",net_resolver_destroy},
    {"sceNetHtons",net_htons}, {"sceNetNtohs",net_ntohs}, {"sceNetHtonl",net_htonl}, {"sceNetNtohl",net_ntohl},
    {"sceNetInetPton",net_pton}, {"sceNetInetNtop",net_ntop},
    {"sceNetSocket",net_unreachable}, {"sceNetConnect",net_unreachable}, {"sceNetBind",net_unreachable},
    {"sceNetListen",net_unreachable}, {"sceNetAccept",net_unreachable}, {"sceNetSend",net_unreachable},
    {"sceNetSendto",net_unreachable}, {"sceNetRecv",net_unreachable}, {"sceNetRecvfrom",net_unreachable},
    {"sceNetSetsockopt",net_unreachable}, {"sceNetGetsockopt",net_unreachable},
    {"sceNetGetsockname",net_unreachable}, {"sceNetShutdown",net_unreachable},
    {"sceNetSocketClose",net_unreachable}, {"sceNetSocketAbort",net_unreachable},
    {"sceNetEpollControl",net_unreachable}, {"sceNetEpollWait",net_unreachable}, {"sceNetEpollAbort",net_unreachable},
    {"sceNetResolverStartNtoa",net_unreachable}, {"sceNetResolverStartAton",net_unreachable},
    {"sceNetCtlGetState",netctl_state}, {"sceNetCtlGetInfo",netctl_info},
    {"sceNetCtlRegisterCallback",netctl_register}, {"sceNetCtlCheckCallback",netctl_check},
    {"sceNetCtlUnregisterCallback",netctl_unregister}, {"sceNetCtlGetNatInfo",netctl_nat},
    {"sceSslInit",lib_init_id}, {"sceSslTerm",ok_void},
    {"sceHttpInit",lib_init_id}, {"sceHttpTerm",ok_void},
    {"sceHttpCreateTemplate",http_object}, {"sceHttpDeleteTemplate",ok_void},
    {"sceHttpCreateConnectionWithURL",http_object}, {"sceHttpCreateRequestWithURL",http_object},
    {"sceHttpSendRequest",http_fail}, {"sceHttpCreateEpoll",http_epoll},
    {"sceHttpSetNonblock",ok_void}, {"sceHttpSetConnectTimeOut",ok_void},
    {"sceHttpsEnableOption",ok_void}, {"sceHttpsDisableOption",ok_void},
    {"sceHttpAddRequestHeader",ok_void}, {"sceHttpSetRequestContentLength",ok_void},
    {"sceHttpDeleteConnection",ok_void}, {"sceHttpDeleteRequest",ok_void},
    {"sceHttpAbortWaitRequest",ok_void}, {"sceHttpDestroyEpoll",ok_void},
    {"sceHttpSetEpoll",ok_void}, {"sceHttpUnsetEpoll",ok_void}, {"sceHttpWaitRequest",http_wait},
    {"sceHttpGetStatusCode",http_fail}, {"sceHttpGetResponseContentLength",http_fail},
    {"sceHttpReadData",http_fail},
    {"sceNpGetState",np_state}, {"sceNpGetOnlineId",np_get_online_id}, {"sceNpGetNpId",np_get_npid},
    {"sceNpRegisterStateCallback",np_register}, {"sceNpUnregisterStateCallback",ok_void},
    {"sceNpRegisterGamePresenceCallback",np_register_void}, {"sceNpRegisterPlusEventCallback",np_register},
    {"sceNpUnregisterPlusEventCallback",ok_void}, {"sceNpCheckCallback",ok_void},
    {"sceNpSetNpTitleId",ok_void}, {"sceNpNotifyPlusFeature",ok_void}, {"sceNpSetContentRestriction",ok_void},
    {"sceNpCreateAsyncRequest",np_request}, {"sceNpDeleteRequest",ok_void}, {"sceNpAbortRequest",ok_void},
    {"sceNpPollAsync",np_poll}, {"sceNpCheckNpAvailability",np_so_sceNpCheckNpAvailability},
    {"sceNpGetParentalControlInfo",np_so_sceNpGetParentalControlInfo}, {"sceNpCheckPlus",np_so_sceNpCheckPlus},
    {"sceNpGetGamePresenceStatus",np_so_sceNpGetGamePresenceStatus},
    {"sceNpCmpNpId",np_compare}, {"sceNpCmpOnlineId",np_compare},
    {"sceNpAuthCreateAsyncRequest",np_request}, {"sceNpAuthDeleteRequest",ok_void},
    {"sceNpAuthPollAsync",np_poll}, {"sceNpAuthGetAuthorizationCode",np_so_sceNpAuthGetAuthorizationCode},
    {"sceNpLookupCreateTitleCtx",np_request}, {"sceNpLookupDeleteTitleCtx",ok_void},
    {"sceNpLookupCreateAsyncRequest",np_request_ctx}, {"sceNpLookupDeleteRequest",ok_void},
    {"sceNpLookupAbortRequest",ok_void}, {"sceNpLookupPollAsync",np_poll}, {"sceNpLookupNpId",np_so_sceNpLookupNpId},
    {"sceNpScoreCreateNpTitleCtx",np_request_ctx}, {"sceNpScoreDeleteNpTitleCtx",ok_void},
    {"sceNpScoreCreateRequest",np_request}, {"sceNpScoreDeleteRequest",ok_void}, {"sceNpScoreAbortRequest",ok_void},
    {"sceNpWebApiInitialize",lib_init_id}, {"sceNpWebApiTerminate",ok_void},
    {"sceNpWebApiCreateContext",np_so_sceNpWebApiCreateContext},
    {"sceNpWebApiCreateRequest",np_so_sceNpWebApiCreateRequest}, {"sceNpWebApiSendRequest",np_so_sceNpWebApiSendRequest},
    {"sceNpWebApiDeleteRequest",ok_void}, {"sceNpWebApiAbortRequest",ok_void},
    {"sceNpWebApiDeleteContext",ok_void}, {"sceNpWebApiReadData",np_so_sceNpWebApiReadData},
    {"sceNpWebApiGetHttpStatusCode",np_so_sceNpWebApiGetHttpStatusCode}, {"sceNpWebApiGetHttpResponseHeaderValue",np_so_sceNpWebApiGetHttpResponseHeaderValue},
    {"sceNpWebApiGetHttpResponseHeaderValueLength",np_so_sceNpWebApiGetHttpResponseHeaderValueLength},
    {"sceNpWebApiCreatePushEventFilter",np_so_sceNpWebApiCreatePushEventFilter}, {"sceNpWebApiDeletePushEventFilter",ok_void},
    {"sceNpWebApiRegisterPushEventCallback",np_so_sceNpWebApiRegisterPushEventCallback}, {"sceNpWebApiUnregisterPushEventCallback",ok_void},
    {"sceNpWebApiUtilityParseNpId",np_so_sceNpWebApiUtilityParseNpId},
    {"sceNpMatching2ContextStart",np_so_sceNpMatching2ContextStart}, {"sceNpMatching2ContextStop",ok_void},
    {"sceNpMatching2DestroyContext",ok_void},
    {"sceNpMatching2RegisterContextCallback",ok_void}, {"sceNpMatching2RegisterLobbyEventCallback",ok_void},
    {"sceNpMatching2RegisterRoomEventCallback",ok_void}, {"sceNpMatching2RegisterSignalingCallback",ok_void},
    {"sceNpMatching2SetDefaultRequestOptParam",ok_void},
    {"sceNpMatching2CreateJoinRoom",np_so_sceNpMatching2CreateJoinRoom}, {"sceNpMatching2JoinRoom",np_so_sceNpMatching2JoinRoom},
    {"sceNpMatching2LeaveRoom",np_so_sceNpMatching2LeaveRoom}, {"sceNpMatching2SearchRoom",np_so_sceNpMatching2SearchRoom},
    {"sceNpMatching2GetServerId",np_so_sceNpMatching2GetServerId}, {"sceNpMatching2GetWorldInfoList",np_so_sceNpMatching2GetWorldInfoList},
    {"sceNpMatching2GetLobbyInfoList",np_so_sceNpMatching2GetLobbyInfoList}, {"sceNpMatching2JoinLobby",np_so_sceNpMatching2JoinLobby},
    {"sceNpMatching2LeaveLobby",np_so_sceNpMatching2LeaveLobby}, {"sceNpMatching2GrantRoomOwner",np_so_sceNpMatching2GrantRoomOwner},
    {"sceNpMatching2KickoutRoomMember",np_so_sceNpMatching2KickoutRoomMember}, {"sceNpMatching2SetRoomDataExternal",np_so_sceNpMatching2SetRoomDataExternal},
    {"sceNpMatching2SetRoomDataInternal",np_so_sceNpMatching2SetRoomDataInternal}, {"sceNpMatching2SetRoomMemberDataInternal",np_so_sceNpMatching2SetRoomMemberDataInternal},
    {"sceNpMatching2SignalingGetConnectionStatus",np_so_sceNpMatching2SignalingGetConnectionStatus}, {"sceNpMatching2SignalingGetPingInfo",np_so_sceNpMatching2SignalingGetPingInfo},
    {"sceNpSignalingDeleteContext",ok_void}, {"sceNpSignalingActivateConnection",np_so_sceNpSignalingActivateConnection},
    {"sceNpSignalingDeactivateConnection",ok_void}, {"sceNpSignalingGetConnectionStatus",np_so_sceNpSignalingGetConnectionStatus},
    {"sceNpScoreCensorComment",np_so_sceNpScoreCensorComment}, {"sceNpScoreSanitizeComment",np_so_sceNpScoreSanitizeComment},
    {"sceNpScoreGetBoardInfo",np_so_sceNpScoreGetBoardInfo}, {"sceNpScoreGetGameData",np_so_sceNpScoreGetGameData},
    {"sceNpScoreGetRankingByNpIdPcId",np_so_sceNpScoreGetRankingByNpIdPcId}, {"sceNpScoreGetRankingByRange",np_so_sceNpScoreGetRankingByRange},
    {"sceNpScoreRecordGameData",np_so_sceNpScoreRecordGameData}, {"sceNpScoreRecordScore",np_so_sceNpScoreRecordScore},
    {"sceNpScoreSetPlayerCharacterId",ok_void},
    {"sceVoiceCreatePort",voice_port}, {"sceVoiceDeletePort",ok_void},
    {"sceVoiceConnectIPortToOPort",ok_void}, {"sceVoiceDisconnectIPortFromOPort",ok_void},
    {"sceVoiceStart",ok_void}, {"sceVoiceStop",ok_void}, {"sceVoiceGetPortInfo",voice_info},
    {"sceVoiceReadFromOPort",voice_read}, {"sceVoiceWriteToIPort",voice_write},
    {"sceAudioInInput",audio_in_open}, {"sceAudioInClose",audio_in_open},
    {"sceNpMatching2Initialize",ok_void}, {"sceNpMatching2Terminate",ok_void},
    {"sceNpMatching2CreateContext",np_so_sceNpMatching2CreateContext},
    {"sceNpSignalingInitialize",ok_void}, {"sceNpSignalingTerminate",ok_void},
    {"sceNpSignalingCreateContext",np_so_sceNpSignalingCreateContext},
    {"sceCommonDialogInitialize",common_init},
    {"sceMsgDialogInitialize",msg_init}, {"sceMsgDialogOpen",msg_open},
    {"sceMsgDialogUpdateStatus",msg_status}, {"sceMsgDialogTerminate",msg_term},
    {"sceSaveDataDialogInitialize",save_init}, {"sceSaveDataDialogOpen",save_open},
    {"sceSaveDataDialogUpdateStatus",save_status}, {"sceSaveDataDialogTerminate",save_term},
    {"sceNpProfileDialogInitialize",profile_init}, {"sceNpProfileDialogOpen",profile_open},
    {"sceNpProfileDialogUpdateStatus",profile_status}, {"sceNpProfileDialogTerminate",profile_term},
    {"sceNpProfileDialogGetResult",profile_result},
    {"sceNpCommerceDialogInitialize",commerce_init}, {"sceNpCommerceDialogOpen",commerce_open},
    {"sceNpCommerceDialogUpdateStatus",commerce_status}, {"sceNpCommerceDialogTerminate",commerce_term},
    {"sceImeDialogInit",ime_init}, {"sceImeDialogGetStatus",ime_status}, {"sceImeDialogGetResult",ime_result},
    {"sceImeDialogTerm",ime_term}, {"sceImeDialogAbort",ime_term},
    {"scePlayGoInitialize",playgo_init}, {"scePlayGoOpen",playgo_open}, {"scePlayGoGetChunkId",playgo_chunk_ids},
    {"scePlayGoGetLocus",playgo_locus}, {"scePlayGoSetInstallSpeed",playgo_speed},
    {"scePlayGoGetInstallSpeed",playgo_get_speed}, {"scePlayGoGetEta",playgo_eta},
    {"scePlayGoGetProgress",playgo_progress}, {"scePlayGoGetToDoList",playgo_todo},
    {"scePlayGoPrefetch",playgo_prefetch}, {"scePlayGoGetLanguageMask",playgo_get_languages},
    {"scePlayGoSetLanguageMask",playgo_set_languages},
    {"sceSaveDataDialogGetStatus",save_status}, {"sceSaveDataDialogGetResult",save_result},
    {"sceSaveDataDialogIsReadyToDisplay",save_ready}, {"sceSaveDataDialogProgressBarSetValue",save_progress},
    {"sceSaveDataDialogClose",save_close},
    {"sceErrorDialogInitialize",error_init}, {"sceErrorDialogOpen",error_open},
    {"sceErrorDialogUpdateStatus",error_status}, {"sceErrorDialogTerminate",error_term},
    {"sceInvitationDialogTerminate",invitation_term},
    {"sceAppContentAddcontMount",addcont_mount}, {"sceAppContentAddcontEnqueueDownload",addcont_download},
    {"sceAppContentDownloadDataGetAvailableSpaceKb",download_space},
    {"sceRemoteplayInitialize",remoteplay_init},
    {"sceMouseInit",ok_void}, {"sceMouseOpen",mouse_open}, {"sceMouseRead",mouse_read}, {"sceMouseClose",mouse_close},
    {"sceAudioInOpen",audio_in_open},
    {"sceDiscMapIsRequestOnHDD",discmap_on_hdd}, {"sceDiscMap_8A828CAEE7EDD5E9",discmap_8a82},
    {"sceVoiceInit",ok_void}, {"sceVoiceEnd",ok_void},
};
/* Co-op (BB_ONLINE=1): network and PSN calls go to the shadNet libraries in bbgpu when they
 * implement them. Trophies, voice and the store/profile dialogs stay here. */
static int online_symbol(const char *symbol) {
    static const char *const online[]={"sceNet","sceNp","sceHttp","sceSsl"};
    static const char *const local[]={"sceNpTrophy","sceNpCommerce","sceNpProfileDialog"};
    int match=0;
    for (size_t i=0;i<sizeof(online)/sizeof(*online);++i)
        if (!strncmp(symbol,online[i],strlen(online[i]))) match=1;
    for (size_t i=0;i<sizeof(local)/sizeof(*local);++i)
        if (!strncmp(symbol,local[i],strlen(local[i]))) match=0;
    return match;
}
uintptr_t runtime_services_resolve(const char *name) {
    static int online=-1;
    if (online<0) { const char *v=getenv("BB_ONLINE"); online=v && v[0]=='1'; }
    if (online) {
        const char *symbol=runtime_symbol(name);
        if (symbol && online_symbol(symbol)) {
            uintptr_t address=bbgpu_resolve(name);
            if (address) return address;
            printf("Co-op: %s has no online version; using the offline one\n",symbol);
        }
    }
    return RUNTIME_LOOKUP(exports,name);
}
