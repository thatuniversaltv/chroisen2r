/* The rebirth recipes fit on one page. Ignore empty cells before the
   original can select one or read its price. */
#include "../../decomp/include/item-banks.h"
#include "../../decomp/include/item-globals.h"
extern void C2R_orig_KeyMakeRebirthSet(int,int), C2R_orig_TouchMakeRebirthSet(int,int);
extern int GetMenuStateDepth(void);
extern void SetMenuStateVal2(int,int);
static int recipe(int cell) {
    return cell>=0 && cell<LoadItemCount && cell<9 && MartItem.records[cell].kind;
}
void TouchMakeRebirthSet(int area,int kind) {
    if (area>=11 && area<=35 && !recipe(area-11)) return;
    SetMenuStateVal2(0,3);
    C2R_orig_TouchMakeRebirthSet(area,kind);
}
void KeyMakeRebirthSet(int key,int kind) {
    int depth=GetMenuStateDepth();
    if ((depth==3 && key==-5 && !recipe(GetMenuStateVal(3))) ||
        (depth==2 && (key==-5 || key==-2) && !recipe(0))) return;
    SetMenuStateVal2(0,3);
    C2R_orig_KeyMakeRebirthSet(key,kind);
}
