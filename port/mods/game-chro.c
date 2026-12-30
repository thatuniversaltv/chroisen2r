/* Synchronous offline shop server. Keep the wallet independent of character
   checkpoints so replaying an old save cannot pay the same objective twice. */
#include "port-mods.h"
#include "game-files.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define C2R_PORT 1
#include "../../decomp/include/menu-state.h"
#include "../../decomp/include/player.h"
#include "../../decomp/include/entity.h"
#include "../../decomp/include/item-globals.h"
#include "../../decomp/include/runtime-globals.h"

extern int GetMenuStateVal(int), CanSave(void), SetValENCODE(int *,int);
extern int getItemKind(int,unsigned,int);
extern void CallPopup(int,int,int);
extern int port_limits_load(void), port_limits_save(void);
typedef struct Wallet {
    char path[GAME_PATH];
    unsigned char data[61];
    size_t bytes;
    int balance;
} Wallet;

static int read_wallet(Wallet *w) {
    *w = (Wallet){.data={'C','H','R','O',0,0,0,0,1},.bytes=9};
    if (!game_file_path(w->path,"%s/chro%u.dat",SelectedSaveSlot)) return 0;
    FILE *f = fopen(w->path,"rb");
    if (!f) return errno == ENOENT;
    w->bytes = fread(w->data,1,sizeof w->data,f);
    int ok = !ferror(f);
    fclose(f);
    memcpy(&w->balance,w->data+4,4);
    return ok && w->balance >= 0 && !memcmp(w->data,"CHRO",4) &&
           (w->bytes == 9 || (w->bytes == 60 && !memcmp(w->data+9,"QR01",4)));
}
static int write_wallet(Wallet *w) {
    memcpy(w->data+4,&w->balance,4);
    return game_publish(w->path,w->data,w->bytes,0);
}
static void display_balance(int value) {
    /* A wallet update must not consume combat RNG. */
    long long seed = Next_Seed;
    MyCHROKey = SetValENCODE(&MyCHRO,value);
    Next_Seed = seed;
}

static int requested;
static int earning;
int port_game_add_chro(int amount) {
    if (!earning || amount <= 0 || amount > INT32_MAX-requested) return 0;
    requested += amount;
    return 1;
}
static int credit(int side, unsigned id) {
    Wallet w;
    if (!read_wallet(&w)) return -1;
    if (side >= 0) {
        unsigned char *paid = w.data + (side ? 35 : 13) + id/8;
        unsigned mask = 1u << (id%8);
        if (*paid & mask) return 0;
        *paid |= mask;
        memcpy(w.data+9,"QR01",4);
        w.bytes = 60;
    }
    if (requested > INT32_MAX-w.balance) return -1;
    w.balance += requested;
    if (!write_wallet(&w)) return -1;
    display_balance(w.balance);
    return requested;
}
void port_game_enemy(int index) {
    if (!port_game_enabled("chro_monster_drops")) return;
    Entity *e = &gEntity.entities[index];
    C2rEnemyKilled event = {e->type,e->level,e->x,e->y,e->type==13,e->type,gEntity.entities[0].level};
    requested = 0;
    earning = 1;
    port_mods_event("enemy_killed",&event);
    earning = 0;
    if (requested && credit(-1,0)<0) port_game_message("Cannot save offline Chro wallet");
}
int port_game_quest(int side, unsigned id) {
    if (id >= (side?195u:173u) || (side && (Xion.record.completedQuests[id/8] & (1u<<(id%8))))) return 1;
    C2rQuestCompleted event = {side,id,1};
    requested = 0;
    earning = 1;
    port_mods_event("quest_completed",&event);
    earning = 0;
    if (!requested) return 1;
    int amount = credit(side,id);
    if (amount < 0) {
        port_game_message("Cannot save offline Chro wallet");
        return 0;
    }
    if (amount) {
        char text[48];
        snprintf(text,sizeof text,"+%d Chro",amount);
        port_game_notice(text,6);
    }
    return 2;
}
void port_game_rewarded(int result) {
    extern int bulk_fuse_exchanging(void);
    if (bulk_fuse_exchanging()) return;
    if (result == 2 && !CanSave() && !game_checkpoint()) port_game_message("Cannot save quest checkpoint");
    port_mods_event("quest_rewarded",NULL);
}

/* the slot's offline wallet, for the offline server's reply to request 4 (port/host/offline-server.c). */
int port_game_chro_balance(void) {
    Wallet w;
    return read_wallet(&w) ? w.balance : 0;
}

int port_game_chro_open(int kind) {
    if (kind != 4 || GetMenuStateVal(0) != 20) return 0;
    Wallet w;
    if (!read_wallet(&w)) port_game_message("Invalid offline Chro wallet");
    else display_balance(w.balance);
    return 1;
}
/* once a save has loaded into the field, show the slot's wallet balance (it showed 0 until the shop or a
   reward refreshed it; the stored value was right). Only when the slot has a wallet file, so a game that never
   earned Chro keeps its state untouched. Called by port/host/main.c after each tick. */
void port_game_chro_after_tick(void) {
    static int pending = 1; /* set on the title and slot screens, cleared once the loaded game reaches the field */
    PortGameState s;
    Wallet w;
    port_game_state(&s);
    if (!s.loaded) pending = 1;
    else if (pending && s.menu == 2) {
        pending = 0;
        if (read_wallet(&w)) {
            FILE *f = fopen(w.path, "rb");
            if (f) fclose(f), display_balance(w.balance);
            if (f && getenv("C2R_MODS_TRACE")) {
                extern int GetValDECODE(int, int);
                fprintf(stderr, "chro: slot %u wallet %d shown after load (MyCHRO decodes to %d)\n", (unsigned)SelectedSaveSlot,
                        w.balance, GetValDECODE(MyCHRO, MyCHROKey));
            }
        }
    }
}
int port_game_shop_price(int price,int icon) {
    return port_mods_filter_int("shop_price",price,1,&icon);
}

/* Admission (including the space and balance checks) stays in KeyChroItemBuy. */
void port_game_buy(int product,int amount,int icon) {
    int tab = product/100, row = product%100;
    int extra[] = {tab,row};
    Wallet w;
    if (product < 0 || tab>4 || row>=LoadItemCount || (!tab && row>=6) || amount<0 ||
        !read_wallet(&w) || (tab ? amount>w.balance : amount>INT32_MAX-w.balance)) {
        port_game_message("Offline purchase unavailable");
        return;
    }
    if (!port_limits_load()) { port_game_message("Cannot read purchase counts"); return; }
    if (port_game_enabled("chro_purchase_limits") && !port_mods_filter_int("shop_can_buy",icon,2,extra)) {
        port_game_message("Purchase limit reached.");
        return;
    }
    if (tab) getItemKind(34,tab,row);
    if (!game_checkpoint()) { port_game_message("Cannot save purchase"); return; }
    w.balance += tab ? -amount : amount;
    if (!write_wallet(&w)) { port_game_message("Cannot save offline Chro wallet"); return; }
    display_balance(w.balance);
    C2rShopBought event = {icon,tab,row};
    port_mods_event("shop_bought",&event);
    if (!port_limits_save()) port_game_message("Cannot save purchase counts");
    CallPopup(tab ? 95 : 221,tab ? 7 : 0,0);
}

void port_game_pack_text(char *text) {
    char *price = strchr(text,'$');
    if (!price) return;
    char *end = price+1+strspn(price+1,"0123456789.");
    if (end-price < 4) return;
    memcpy(price,"Free",4);
    memmove(price+4,end,strlen(end)+1);
}
#include "crafter.inc"
