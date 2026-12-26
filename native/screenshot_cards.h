#pragma once
#include "studio_launch.h"

// Keep the actual frame only for the life of its result card. A delayed click
// must never open whatever happens to be on the clipboard at that moment.
typedef struct ShotCard {
    struct ShotCard *next;
    uint64_t id;
    int x,y,w,h;
    uint32_t pixels[];
} ShotCard;
static ShotCard *shot_cards;
static size_t shot_card_bytes;

static size_t shot_card_size(const ShotCard *card) {
    return (size_t)card->w*card->h*4;
}

static void shot_card_drop(ShotCard **link) {
    ShotCard *card=*link;
    *link=card->next;
    shot_card_bytes-=shot_card_size(card);
    free(card);
}

static void shot_card_keep(const Screenshot *s,RECT area) {
    int w=area.right-area.left, h=area.bottom-area.top;
    size_t size=(size_t)w*h*4;
    // Bound memory when the user takes long bursts of large captures.
    if (shot_cards && !shot_cards->id) shot_card_drop(&shot_cards);
    while (shot_cards && shot_card_bytes+size>PP_MAX_CLIP_BYTES) {
        ShotCard **oldest=&shot_cards;
        while ((*oldest)->next) oldest=&(*oldest)->next;
        shot_card_drop(oldest);
    }
    ShotCard *item=malloc(sizeof(*item)+size);
    if (!item) return;
    *item=(ShotCard){.next=shot_cards,.x=s->x+area.left,.y=s->y+area.top,.w=w,.h=h};
    for (int i=0;i<h;++i)
        memcpy(item->pixels+(size_t)i*w,s->original.pixels+(size_t)(area.top+i)*s->w+area.left,(size_t)w*4);
    shot_card_bytes+=size;
    shot_cards=item;
}

// 0 binds the just-copied result. 5 releases it after the exit animation.
// The expanded Blood menu sends only the final selection, never "quick".
int32_t pp_win_shot_card(uint64_t id,uint32_t action) {
    static const wchar_t *verbs[]={NULL,L"card-1",L"capture-pin",L"capture-save"};
    if (!id) return 0;
    if (action==0) {
        if (!shot_cards || shot_cards->id) return 0;
        shot_cards->id=id;
        return 1;
    }
    ShotCard **link=&shot_cards;
    while (*link && (*link)->id!=id) link=&(*link)->next;
    ShotCard *item=*link;
    if (!item) return 0;
    if (action==5) { shot_card_drop(link); return 1; }
    wchar_t choice[32];
    const wchar_t *verb;
    if (action < ARRAYSIZE(verbs)) verb = verbs[action];
    else if ((action >= 6 && action <= 13) || (action >= 1000 && action <= 61000) ||
             (action >= 65536 && action < 131072)) {
        swprintf(choice, ARRAYSIZE(choice), L"card-%u", action);
        verb = choice;
    } else return 0;
    return studio_frame(verb,item->pixels,item->w,item->x,item->y,item->w,item->h,true);
}
