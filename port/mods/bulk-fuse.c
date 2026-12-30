/* The two original recipes. Run between ticks, while the menu still owns its selection. */
#include "game-files.h"
#include "../host/viewport.h"
#include <stdio.h>
#include <string.h>
#define C2R_PORT 1
#include "../../decomp/include/entity.h"
#include "../../decomp/include/frame-buffer.h"
#include "../../decomp/include/geometry.h"
#include "../../decomp/include/image.h"
#include "../../decomp/include/menu.h"
#include "../../decomp/include/menu-state.h"
#include "../../decomp/include/player.h"
#include "../../decomp/include/popup.h"
#include "../../decomp/include/quest.h"
#include "../../decomp/include/runtime-globals.h"
#include "../../decomp/include/selected-items.h"
#include "../../decomp/include/sub-quest.h"
#include "../../decomp/include/world-state.h"

extern void SetMenuStateVal(int, int), DrawUIBox24WidthAlpha2(Image24 *, int, int, int, int, int, int);
extern int GetMenuStateVal(int), getSelectedNpcMenu(int, int), IsCorrectQuestNPC(Entity *, int, int);
extern int GetItCount(const Item *), GetItemCount(int, int), GetIdleSlotCount(void), CanSave(void);
extern int LoadSubQuest(int), QuestInvenCheck(int), IsHasQuest(int), port_game_pending(void);
extern void TrashItemKind(unsigned, unsigned, int), CheckQuest(void), KeySubQuestCoplete(int);
extern int QuestValCheck_GetItem(unsigned, unsigned, int), SetFusion(void);
extern void CheckTitleName(unsigned, unsigned, int), QuestValCheck_ETC(unsigned), Endfusion(void);
extern void DrawUIBox24(Image24 *, int, int, int, int, int), TextDraw_F(const char *, int, int, int, int, int, int);
extern const unsigned short *port_framebuffer(void);

typedef struct Material {
    int kind, number;
} Material;
typedef struct Recipe {
    int quest, actor, slot;
    Material first, second;
} Recipe;
enum { LESS = 1, MORE, ALL, RUN, CLOSE, ROW };
static struct {
    Recipe recipe;
    int shown, focus, pressed, count, most, result, done, grades[8];
    const char *stop;
} panel;

static int usable(int i, Material m) {
    Item *p = &Xion.record.items[i];
    if (i % 25 >= Xion.record.bagCapacity[i / 25] || p->kind != m.kind || p->number != m.number || !p->grade ||
        p->grade > 7 || (p->flags & 32) || GetItCount(p) <= 0)
        return 0;
    for (int j = 0; j < 10; j++)
        if (Xion.record.equipment[j] == i) return 0;
    return 1;
}
static int available(Material m) {
    int total = 0;
    for (int i = 0; i < 125; i++)
        if (usable(i, m)) total += GetItCount(&Xion.record.items[i]);
    for (int i = 0; i < 8; i++) {
        const QuestRecord *q = &Quest.records[i];
        if (q->id != 65535 && q->primaryType == 5 && q->primaryA == m.kind && q->primaryB == m.number)
            total -= q->primaryC ? q->primaryC : 1;
    }
    return total > 0 ? total : 0;
}
static int selected(Item *item, Material *m) {
    for (int i = 0; i < 125; i++)
        if (item == &Xion.record.items[i]) {
            *m = (Material){item->kind, item->number};
            return (m->kind == 32 || m->kind == 33) && usable(i, *m);
        }
    return 0;
}
static int stone_quest(int id) { return (id >= 12 && id <= 14) || (id >= 18 && id <= 20); }
static int list(void) {
    int npc = Xion.record.npc;
    return !gPopup[0] && GetMenuStateVal(0) == 12 && MenuStateDepth == 2 && npc > 0 && npc < 25 &&
           NPCSubQuestcount > 0 && NPCSubQuestcount <= 125 && Xion.record.mainQuest > 7 &&
           getSelectedNpcMenu(gEntity.entities[npc].dialogue, GetMenuStateVal(1)) == 1;
}
static int choice(Recipe *r) {
    int npc = Xion.record.npc, row = GetMenuStateVal(2);
    *r = (Recipe){.slot = SelectedSaveSlot};
    if (gPopup[0] == 125 && !PopupFrame.value && GetMenuStateVal(0) == 9)
        return selected(pSelectedItem.items[0], &r->first) && selected(pSelectedItem.items[1], &r->second) &&
               (r->first.kind != r->second.kind || r->first.number != r->second.number);
    if (!list() || row < 0 || row >= NPCSubQuestcount) return 0;
    int id = NPCSubQuest[row].id;
    if (!stone_quest(id) || IsHasQuest(id) || !IsCorrectQuestNPC(&gEntity.entities[npc], id < 18 ? 100 : 101, 0))
        return 0;
    r->quest = id;
    r->actor = npc;
    r->first = (Material){33, id < 18 ? 180 + id - 12 : 184 + id - 18};
    r->second = (Material){33, r->first.number + 1};
    return 1;
}
static int rounds(Recipe r) {
    int a = available(r.first);
    if (r.quest) return a / 10;
    int b = available(r.second);
    return a < b ? a : b;
}
static Item *take(Material m, Item *preferred) {
    Item *first = NULL;
    for (int i = 0; i < 125; i++)
        if (usable(i, m)) {
            Item *p = &Xion.record.items[i];
            if (p == preferred) return p;
            if (!first) first = p;
        }
    return first;
}

/* Save the entire batch once, including a first completion with offline Chro. */
static int exchanging;
int bulk_fuse_exchanging(void) { return exchanging; }
static const char *exchange(Recipe r) {
    int n = r.first.number, before = GetItemCount(33, n + 1);
    /* TrashItemKind scans all open stacks. Do not let it take a protected one. */
    for (int i = 0; i < 125; i++) {
        Item *p = &Xion.record.items[i];
        if (i % 25 < Xion.record.bagCapacity[i / 25] && p->kind == 33 && p->number == n && !usable(i, r.first))
            return "Stone locked";
    }
    /* Do not stack a collection notice for every ten stones. */
    unsigned char messages[5 * 104];
    memcpy(messages, FM_getItem, sizeof messages);
    int slot = LoadSubQuest(r.quest);
    memcpy(FM_getItem, messages, sizeof messages);
    if (slot < 1) return "Quest list full";
    CheckQuest(); /* KeySubQuestPop recounts before clamping to the byte counter. */
    QuestRecord *q = &Quest.records[slot];
    if (q->primaryType != 5 || q->primaryA != 33 || q->primaryB != n || q->primaryC != 10 || q->rewardKind != 33 ||
        q->rewardIndex != n + 1 || q->rewardCount != 1 || q->packedA || q->packedB || q->repeatPolicy ||
        q->nextQuest != 10000 || q->current != q->required)
        return "Cannot exchange";
    if (!QuestInvenCheck(slot)) return "Bag full";
    TrashItemKind(33, n, 10);
    QuestValCheck_GetItem(33, n, 0);
    CheckQuest();
    int saved = PopupState.values[0];
    PopupState.values[0] = r.quest;
    exchanging = 1;
    KeySubQuestCoplete(-5);
    exchanging = 0;
    PopupState.values[0] = saved;
    if (GetItemCount(33, n + 1) != before + 1) return "Cannot exchange";
    return NULL;
}

typedef struct Snapshot {
    Player player;
    QuestStorage quests;
    SelectedItemBank selection;
    long long seed;
} Snapshot;
static void remember(Snapshot *s) {
    s->player = Xion.record;
    s->quests = Quest;
    s->selection = pSelectedItem;
    s->seed = Next_Seed;
}
static void restore(const Snapshot *s) {
    Xion.record = s->player;
    Quest = s->quests;
    pSelectedItem = s->selection;
    Next_Seed = s->seed;
    CheckQuest();
}
static void run(void) {
    static Snapshot start, step;
    Recipe r = panel.recipe;
    Item *a = pSelectedItem.items[0], *b = pSelectedItem.items[1];
    panel.result = 1;
    panel.stop = NULL;
    if (CanSave() || port_game_pending()) {
        panel.stop = "Cannot save now";
        return;
    }
    for (int i = 0; i < 5; i++)
        if (Xion.record.bagCapacity[i] > 25) {
            panel.stop = "Check bag";
            return;
        }
    remember(&start);
    while (panel.done < panel.count) {
        if (!rounds(r)) {
            panel.stop = "Not enough items";
            break;
        }
        /* GetItemGrade writes to the first free slot even before its roll. */
        if (!GetIdleSlotCount()) {
            panel.stop = "Bag full";
            break;
        }
        remember(&step);
        if (r.quest)
            panel.stop = exchange(r);
        else {
            pSelectedItem.items[0] = a = take(r.first, a);
            pSelectedItem.items[1] = b = take(r.second, b);
            if (!a || !b || SetFusion() != 1)
                panel.stop = "Fusion failed";
            else {
                int grade = pSelectedItem.items[0]->grade;
                if (grade < 1 || grade > 7)
                    panel.stop = "Fusion failed";
                else {
                    panel.grades[grade]++;
                    CheckTitleName(10, ~0u, 1);
                    QuestValCheck_ETC(4);
                }
            }
        }
        if (panel.stop) {
            restore(&step);
            break;
        }
        panel.done++;
    }
    if (panel.done && !game_checkpoint()) {
        restore(&start);
        panel.done = 0;
        memset(panel.grades, 0, sizeof panel.grades);
        panel.stop = "Could not save";
    }
    if (!r.quest && panel.done) Endfusion();
}

static void text(const char *s, int x, int y, int color) {
    TextDraw_F(s, x + RelPos.values[0], y + RelPos.values[1], color, 17, 2, 1);
}
static void frame(int x, int y, int w, int h) {
    for (int i = 0; i < 4; i++)
        DrawUIBox24(&I_Default24[23], x - w / 2, y, w, h, 2);
    DrawUIBox24WidthAlpha2(&I_MainUI24[137], x - w / 2 + 8, y + 8, w - 16, 25, 255, 0);
}
static int center(void) { return port_width() / 2 + (port_width() >= 800 ? 320 : port_width() / 2 - 80); }
typedef struct Button {
    int x, y, w;
    const char *label;
} Button;
static Button button(int id) {
    int x = center();
    if (id >= ROW) {
        int step = NPCSubQuestcount <= 6 ? 62 : NPCSubQuestcount == 7 ? 52 : 44;
        int top = NPCSubQuestcount <= 6 ? 100 : 95;
        return (Button){port_width() / 2 - 320, top + (id - ROW) * step, 118, "Many"};
    }
    if (id == LESS) return (Button){x - 36, 200, 64, "-"};
    if (id == MORE) return (Button){x + 36, 200, 64, "+"};
    if (id == ALL) return (Button){x, 254, 136, "All"};
    if (id == RUN) return (Button){x, 314, 136, panel.recipe.quest ? "Exchange" : "Fuse"};
    return (Button){port_width() / 2, 370, 164, "OK"};
}
static void draw_button(int id) {
    Button b = button(id);
    int active = panel.focus == id || panel.pressed == id || id == ROW + GetMenuStateVal(2);
    for (int i = 0; i < 4; i++) DrawUIBox24(&I_Default24[23], b.x - b.w / 2, b.y, b.w, 48, 2);
    DrawUIBox24(&I_Default24[8], b.x - b.w / 2, b.y, b.w, 48, 2);
    text(b.label, b.x, b.y + 12, active ? 3 : 1);
}
static void draw(void) {
    char line[80];
    Recipe r = panel.recipe;
    int x = center();
    if (panel.result) {
        x = port_width() / 2;
        frame(x, 46, 364, 390);
        snprintf(line, sizeof line, "%s   %d of %d", r.quest ? "EXCHANGE" : "FUSION", panel.done, panel.count);
        text(line, x, 74, 9);
        if (r.quest) {
            text(r.quest < 18 ? "Strengthening stones" : "Enchanting stones", x, 154, 1);
            snprintf(line, sizeof line, "%d x %c", 10 * panel.done, "CBAS"[r.first.number % 4]);
            text(line, x, 210, 1);
            snprintf(line, sizeof line, "Received   %d x %c", panel.done, "CBAS"[r.second.number % 4]);
            text(line, x, 254, 3);
        } else
            for (int i = 1; i <= 7; i++) {
                snprintf(line, sizeof line, "Grade %d     x %d", i, panel.grades[i]);
                text(line, x, 113 + 26 * i, panel.grades[i] ? 3 : 1);
            }
        text(panel.stop ? panel.stop : "Complete", x, 332, panel.stop ? 2 : 3);
        draw_button(CLOSE);
        return;
    }
    frame(x, 51, 154, 364);
    text(r.quest ? "Stones" : "Pairs", x, 78, 9);
    snprintf(line, sizeof line, "%d / %d", panel.count, panel.most);
    text(line, x, 127, 1);
    if (r.quest)
        snprintf(line, sizeof line, panel.count < 100 ? "%d %c  >  %d %c" : panel.count < 1000 ? "%d %c > %d %c" : "%d %c>%d %c", panel.count * 10,
                 "CBAS"[r.first.number % 4], panel.count, "CBAS"[r.second.number % 4]);
    else
        snprintf(line, sizeof line, "%d random", panel.count);
    text(line, x, 159, 3);
    for (int i = LESS; i <= RUN; i++)
        draw_button(i);
    text(panel.focus ? "Back" : r.quest ? "Right" : "Up", x, 373, 1);
}

void bulk_fuse_draw(void) {
    Recipe r;
    if (!port_game_enabled("bulk_fuse")) {
        memset(&panel, 0, sizeof panel);
        return;
    }
    if (panel.shown && panel.result && GetMenuStateVal(0) == (panel.recipe.quest ? 12 : 9) &&
        SelectedSaveSlot == panel.recipe.slot && (!gPopup[0] || gPopup[0] == 125)) {
        draw();
    } else {
        int buttons = 0;
        if (list() && port_width() >= 800)
            for (int i = 0; i < NPCSubQuestcount && i < 8; i++)
                if (stone_quest(NPCSubQuest[i].id)) {
                    draw_button(ROW + i);
                    buttons = 1;
                }
        if (!choice(&r)) {
            panel.shown = 0;
            panel.result = 0;
            if (!buttons) {
                panel.pressed = panel.focus = 0;
                return;
            }
        } else {
            if (!panel.shown || panel.result || memcmp(&r, &panel.recipe, sizeof r)) {
                memset(&panel, 0, sizeof panel);
                panel.shown = 1;
                panel.recipe = r;
                panel.count = 1;
            }
            panel.most = rounds(r);
            if (panel.count > panel.most) panel.count = panel.most;
            draw();
        }
    }
    memcpy((void *)port_framebuffer(), getOffScreen()->pixels, (size_t)port_width() * 480 * 2);
}
static void action(int id) {
    Recipe r;
    if (id >= ROW) {
        if (list() && id - ROW < NPCSubQuestcount && stone_quest(NPCSubQuest[id - ROW].id))
            SetMenuStateVal(id - ROW, 2);
        panel.shown = 0;
        return;
    }
    if (id == CLOSE) {
        memset(&panel, 0, sizeof panel);
        return;
    }
    if (!choice(&r) || memcmp(&r, &panel.recipe, sizeof r)) {
        panel.shown = 0;
        return;
    }
    if (id == LESS && panel.count > 1) panel.count--;
    if (id == MORE && panel.count < panel.most) panel.count++;
    if (id == ALL) panel.count = panel.most;
    if (id == RUN) {
        if (panel.count)
            run();
        else
            panel.result = 1, panel.stop = "Not enough items";
    }
    panel.focus = id == ALL ? RUN : id;
}
static int hit(int x, int y) {
    if (list() && port_width() >= 800 && !(panel.shown && panel.result))
        for (int i = 0; i < NPCSubQuestcount && i < 8; i++)
            if (stone_quest(NPCSubQuest[i].id)) {
                Button b = button(ROW + i);
                if (x >= b.x - b.w / 2 && x < b.x + b.w / 2 && y >= b.y && y < b.y + 48) return ROW + i;
            }
    if (!panel.shown) return 0;
    for (int i = panel.result ? CLOSE : LESS; i <= (panel.result ? CLOSE : RUN); i++) {
        Button b = button(i);
        if (x >= b.x - b.w / 2 && x < b.x + b.w / 2 && y >= b.y && y < b.y + 48) return i;
    }
    return 0;
}
int bulk_fuse_input(int event, int x, int y) {
    if (!port_game_enabled("bulk_fuse")) return 0;
    if (!panel.shown && (event < 23 || event > 25 || !list())) return 0;
    if (event == 23) {
        panel.pressed = hit(x, y);
        panel.focus = 0;
        return panel.pressed || (panel.shown && panel.result);
    }
    if (event == 24 || event == 25) {
        int id = panel.pressed;
        if (event == 24) {
            panel.pressed = 0;
            if (id && id == hit(x, y)) action(id);
        }
        return id || (panel.shown && panel.result);
    }
    if (event != 2) return 0;
    if (panel.result) {
        if (x == -5 || x == -16) action(CLOSE);
    } else if (!panel.focus) {
        if (x != (panel.recipe.quest ? -4 : -1)) return 0;
        panel.focus = MORE;
    } else if (x == -16)
        panel.focus = 0;
    else if (x == -5)
        action(panel.focus);
    else if (x == -1)
        panel.focus = panel.focus == RUN ? ALL : panel.focus == ALL ? MORE : 0;
    else if (x == -2)
        panel.focus = panel.focus < ALL ? ALL : panel.focus == ALL ? RUN : MORE;
    else if (x == -3)
        panel.focus = panel.focus == MORE ? LESS : 0;
    else if (x == -4)
        panel.focus = MORE;
    return 1;
}
