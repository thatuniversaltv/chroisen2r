#include "../mods/bulk-fuse.c"
#include <assert.h>
extern int __real_testapi_command(const char *, int *);
extern void SetMenuStateVal(int, int), LoadMainUI(void), LoadTitleNameStr(void), KeyNpcMenu(int), KeyFusion(int);
extern void CallPopup(int, int, int);
extern int GetItemSlotNum(int, int);
#include <stdlib.h>
#include <unistd.h>
extern int getItemKind(int, unsigned, int), __real_game_checkpoint(void), __real_SetFusion(void);
extern void SetfusionEnd(void);
static int saves, deny, interrupt, failRoll;
int __wrap_game_checkpoint(void) {
    saves++;
    return !deny && __real_game_checkpoint();
}
int __wrap_SetFusion(void) {
    int ok = __real_SetFusion();
    if (interrupt && panel.done == 2) _exit(72);
    return failRoll ? 0 : ok;
}
static Recipe pair(int k, int n, int l, int m) {
    pSelectedItem.items[0] = &Xion.record.items[GetItemSlotNum(k, n)];
    pSelectedItem.items[1] = &Xion.record.items[GetItemSlotNum(l, m)];
    return (Recipe){.slot = SelectedSaveSlot, .first = {k, n}, .second = {l, m}};
}
static Recipe quest(int id) {
    int n = id < 18 ? 180 + id - 12 : 184 + id - 18;
    return (Recipe){.slot = SelectedSaveSlot, .quest = id, .first = {33, n}, .second = {33, n + 1}};
}
static void batch(Recipe r, int count) {
    memset(&panel, 0, sizeof panel);
    panel.recipe = r;
    panel.count = count;
    saves = 0;
    if (!r.quest) CallPopup(125, 0, 0);
    run();
    assert(saves == (panel.done || deny ? 1 : 0));
    if (!r.quest && !panel.done) Endfusion();
}
static void check(void) {
    static Snapshot base, before, single;
    LoadMainUI();
    LoadTitleNameStr();
    SetMenuStateVal(9, 0);
    SetMenuStateVal(1, 1);
    SetMenuStateVal(0, 2);
    SetMenuStateVal(0, 3);
    memset(Xion.record.bagCapacity, 25, 5);
    remember(&base);
    for (int i = 0; i < 12; i++) {
        restore(&base);
        int k = i % 2 ? 33 : 32, n = k == 33 ? 180 + i % 3 : 1 + i % 3, m = 184 + i % 3;
        assert(getItemKind(k, n, 140) >= 0 && getItemKind(33, m, 140) >= 0);
        Xion.record.baseStats[4] = i * 10;
        Next_Seed = 100 + i;
        Recipe r = pair(k, n, 33, m);
        remember(&before);
        int count = 0;
        for (; count < 115 && GetIdleSlotCount(); count++) {
            pair(k, n, 33, m);
            if (!__real_SetFusion()) break;
            SetfusionEnd();
        }
        assert(count > 0);
        remember(&single);
        restore(&before);
        batch(r, count);
        assert(panel.done == count && !panel.stop);
        assert(!memcmp(single.player.items, Xion.record.items, sizeof single.player.items));
        assert(!memcmp(single.player.titleCounts, Xion.record.titleCounts, sizeof single.player.titleCounts));
        assert(single.seed == Next_Seed);
        printf("single vs batch %d, %d rounds, bag and seed equal\n", i, count);
    }
    for (int i = 0; i < 6; i++) {
        restore(&base);
        Recipe r = quest((i < 3 ? 12 : 18) + i % 3);
        int n = r.first.number;
        assert(getItemKind(33, n, 380) >= 0);
        remember(&before);
        for (int j = 0; j < 38; j++) {
            int slot = LoadSubQuest(r.quest);
            CheckQuest();
            assert(slot > 0 && QuestInvenCheck(slot));
            TrashItemKind(33, n, 10);
            QuestValCheck_GetItem(33, n, 0);
            CheckQuest();
            PopupState.values[0] = r.quest;
            KeySubQuestCoplete(-5);
        }
        remember(&single);
        restore(&before);
        batch(r, 40);
        fprintf(stderr, "quest %d done %d left %d outputs %d stop %s\n", r.quest, panel.done, GetItemCount(33, n),
                GetItemCount(33, n + 1), panel.stop);
        assert(panel.done == 38 && panel.stop && GetItemCount(33, n + 1) == 38 && !GetItemCount(33, n));
        assert(!memcmp(single.player.items, Xion.record.items, sizeof single.player.items));
        assert(!memcmp(single.player.completedQuests, Xion.record.completedQuests, 40));
        assert(single.seed == Next_Seed);
    }
    restore(&base);
    assert(getItemKind(33, 180, 80) >= 0 && getItemKind(33, 184, 80) >= 0);
    Recipe r = pair(33, 180, 33, 184);
    Item *a = pSelectedItem.items[0];
    int i = a - Xion.record.items;
    assert(rounds(r) == 80);
    a->flags |= 32;
    assert(!rounds(r));
    a->flags = 0;
    Xion.record.equipment[9] = i;
    assert(!rounds(r));
    Xion.record.equipment[9] = 255;
    Xion.record.bagCapacity[0] = i;
    assert(!rounds(r));
    Xion.record.bagCapacity[0] = 25;
    assert(LoadSubQuest(12) > 0 && rounds(r) == 70);
    remember(&before);
    deny = 1;
    batch(r, 5);
    assert(!panel.done && panel.stop && !memcmp(before.player.items, Xion.record.items, sizeof before.player.items));
    deny = 0;
    failRoll = 1;
    batch(r, 5);
    assert(!panel.done && panel.stop && !memcmp(before.player.items, Xion.record.items, sizeof before.player.items));
    failRoll = 0;
    memset(Xion.record.bagCapacity, 0, 5);
    Xion.record.bagCapacity[0] = i + 2;
    batch(r, 5);
    assert(!panel.done && panel.stop && !memcmp(before.player.items, Xion.record.items, sizeof before.player.items));
    batch(quest(12), 5);
    assert(!panel.done && panel.stop);
    restore(&before);
    Xion.record.bagCapacity[0] = i + 3;
    memset(Xion.record.bagCapacity + 1, 0, 4);
    batch(r, 50);
    assert(panel.done > 0 && panel.done < 50 && !strcmp(panel.stop, "Bag full"));
    restore(&before);
    for (i = 1; i < 8; i++)
        Quest.records[i].id = i;
    batch(quest(12), 5);
    assert(!panel.done && !strcmp(panel.stop, "Quest list full"));
    restore(&before);
    CallPopup(125, 0, 0);
    Recipe offered;
    assert(choice(&offered));
    a->kind = 2;
    assert(!choice(&offered));
    a->kind = 33;
    pSelectedItem.items[1] = a;
    assert(!choice(&offered));
    restore(&base);
    assert(getItemKind(33, 182, 10500) >= 0);
    batch(quest(14), 1050);
    assert(panel.done == 1050 && GetItemCount(33, 183) == 1050 && !GetItemCount(33, 182));
    puts("batch checks passed");
}
int __wrap_testapi_command(const char *raw, int *code) {
    int id = 0;
    if (!strncmp(raw, "batchcheck", 10)) {
        check();
        return 1;
    }
    if (!strncmp(raw, "interrupt", 9)) {
        interrupt = 1;
        return 1;
    }
    if (!strncmp(raw, "diag", 4)) {
        fprintf(
            stderr,
            "menu %d depth %d NPC %d count %d popup %d panel %d choice %d quest %d most %d done %d stop %s seed %lld\n",
            GetMenuStateVal(0), MenuStateDepth, Xion.record.npc, NPCSubQuestcount, gPopup[0], panel.shown, panel.focus,
            panel.recipe.quest, panel.most, panel.done, panel.stop, Next_Seed);
        return 1;
    }
    if (sscanf(raw, "smith %d", &id) == 1) {
        LoadMainUI();
        int actor = 1;
        for (int k = 1; k < 25; k++)
            if (gEntity.entities[k].type == 255 && (gEntity.entities[k].dialogue & (id < 18 ? 4 : 32))) {
                actor = k;
                break;
            }
        Xion.record.npc = actor;
        Entity *npc = &gEntity.entities[actor];
        if (!(npc->dialogue & (id < 18 ? 4 : 32))) npc->dialogue = 2 | (id < 18 ? 4 : 32);
        CheckQuest();
        SetMenuStateVal(12, 0);
        SetMenuStateVal(0, 1);
        KeyNpcMenu(-5);
        for (int i = 0; i < NPCSubQuestcount; i++)
            if (NPCSubQuest[i].id == id) SetMenuStateVal(i, 2);
        return 1;
    }
    if (!strncmp(raw, "bagpair", 7)) {
        int offset = !GetItemCount(33, 180) ? 2 : 0;
        LoadMainUI();
        LoadTitleNameStr();
        SetMenuStateVal(9, 0);
        SetMenuStateVal(1, 1);
        SetMenuStateVal(0, 2);
        assert(GetItemCount(33, 180 + offset) && GetItemCount(33, 184 + offset));
        SetMenuStateVal(GetItemSlotNum(33, 180 + offset), 3);
        pSelectedItem.items[0] = &Xion.record.items[GetItemSlotNum(33, 180 + offset)];
        pSelectedItem.items[1] = &Xion.record.items[GetItemSlotNum(33, 184 + offset)];
        CallPopup(124, 0, 0);
        KeyFusion(-5);
        return 1;
    }
    return __real_testapi_command(raw, code);
}
