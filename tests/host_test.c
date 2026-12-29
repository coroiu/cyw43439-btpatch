// Host-side logic test with a fake backplane. Build+run: cc -Isrc tests/host_test.c src/cyw43439_bt_sco_fix.c src/cyw43439_bt_sco_hci.c -o /tmp/host_test && /tmp/host_test
#include <stdio.h>
#include "cyw43439_bt_sco_fix.h"
static uint32_t mem[0x1000000/4]; static int up;
static int bad;   /* the next `bad` reads of the patchram enable word return 0 */
static uint32_t rd(void*c,uint32_t a){ if(a==0x310208 && bad>0){ bad--; return 0; } return up ? mem[a/4] : 0; }
static void wr(void*c,uint32_t a,uint32_t v){ if(up) mem[a/4]=v; }
static void lg(const char*m,void*u){ printf("  log: %s\n",m); }
static int fails;
#define CK(x) do{ if(!(x)){printf("FAIL %d: %s\n",__LINE__,#x);fails++;} }while(0)
int main(void){
 cyw43439_bt_sco_set_log_callback(lg,0); cyw43439_bt_sco_set_log_level(1);
 uint32_t sig[][2]={{0x5AEE8,0x48154601},{0x5FAAC,0xD0642907},{0x44130,0xD00C2843},{0x5FD5C,0xBD102002},{0x37B04,0xB4304BA5},{0x38704,0x69454604},{0x5B1FC,0x0005F819}};
 CK(cyw43439_bt_sco_poll(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_POLL_NONE);   /* unarmed */
 CK(cyw43439_bt_sco_apply_all(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_FIX_ERR_NOT_READY);
 CK(cyw43439_bt_sco_probe(rd,0)==CYW43439_SCO_STATE_CORE_DOWN);
 cyw43439_sco_hci_stats_t st; cyw43439_bt_sco_hci_read_stats(rd,0,&st); CK(!st.valid);
 up=1; mem[0]=0x200400; mem[1]=0x1dd; for(int i=0;i<7;i++) mem[sig[i][0]/4]=sig[i][1];
 CK(cyw43439_bt_sco_probe(rd,0)==CYW43439_SCO_STATE_NOT_APPLIED);
 CK(cyw43439_bt_sco_apply_all(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_FIX_OK);
 CK(cyw43439_bt_sco_probe(rd,0)==CYW43439_SCO_STATE_APPLIED);
 cyw43439_sco_hci_diag_t d; cyw43439_bt_sco_hci_read_diag(rd,0,&d); CK(d.valid && d.hooks_mask==CYW43439_SCO_HOOKS_MASK_FULL);
 CK(cyw43439_bt_sco_poll(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_POLL_NONE);
 CK(cyw43439_bt_sco_debug_force_reset(rd,wr,0)==CYW43439_SCO_STATE_NOT_APPLIED);
 cyw43439_bt_sco_hci_read_stats(rd,0,&st); CK(st.valid && !st.active);
 up=0; CK(cyw43439_bt_sco_poll(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_POLL_NOT_READY); up=1;
 CK(cyw43439_bt_sco_poll(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_POLL_RESET_RECOVERED);
 CK(cyw43439_bt_sco_reset_count()==1);
 cyw43439_bt_sco_hci_read_diag(rd,0,&d); CK(d.hooks_mask==0xBF);
 CK(cyw43439_bt_sco_poll(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_POLL_NONE);
 /* transient bad reads are not a reset, even several checks in a row; a lasting loss is */
 for(int n=1;n<=4;n++){ bad=n; CK(cyw43439_bt_sco_poll(rd,wr,0,CYW43439_SCO_POOL_DEFAULT)==CYW43439_SCO_POLL_NONE); bad=n; CK(cyw43439_bt_sco_hci_is_active(rd,0)); }
 cyw43439_bt_sco_hci_read_diag(rd,0,&d); CK(cyw43439_bt_sco_reset_count()==1 && d.glitches_filtered==4);
 /* link closed: no credits left for the next link */
 mem[0xD6C00/4]=5; mem[0xD6C20/4]=1; mem[0xD6C14/4]=7; cyw43439_bt_sco_link_closed(wr,0);
 CK(mem[0xD6C00/4]==0 && mem[0xD6C20/4]==0 && mem[0xD6C14/4]==7);
 printf(fails?"FAILED\n":"ALL OK\n"); return fails; }
