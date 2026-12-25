#pragma once
// What scripts ask about the player, answered for both players (mp_expr.c).
#define EXPR_EVENT 0x4C454D5045585052ull    // first word of a "yes / no" in the list of events
int MpExpr_Install(void (*logfn)(const char*, ...));
void MpExpr_Event(const unsigned long long* e);    // the other player's yes or no
void MpExpr_Reset(void);
void MpExpr_Dump(const char* path);                // tests
void MpExpr_Tick(void);                            // game thread, every frame
