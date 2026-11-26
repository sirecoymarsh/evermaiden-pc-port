// Integration boundary for target-specific VN features.
// Story screens and input use v0-only hooks in vn_input.c.
#include "hle.h"
#include <stdatomic.h>
_Atomic uint64_t g_vn_movie_ns, g_vn_buttons;
#define NOT_READY(name) bool name(void) { return false; }

NOT_READY(vn_lang_row_visible) NOT_READY(vn_title_up)
NOT_READY(vn_lang_took_horizontal)
NOT_READY(vn_lang_english_ready)
void vn_list_step(int n) { (void)n; }
int vn_list_up(void) { return 0; }
uint64_t vn_lang_filter_buttons(uint64_t b) { return b; }
void vn_lang_row_clicked(int n) { (void)n; }
void vn_lang_row_touched(int n) { (void)n; }
void vn_lang_request(int n) { (void)n; }
int vn_lang_current(void) { return 0; }
void vn_restart_request(int n) { (void)n; }
extern int em_review_mode(void);
extern void em_review_set_mode(int mode);
void vn_qa_set_mode(int n) { em_review_set_mode(n); }
int vn_qa_mode(void) { return em_review_mode(); }
const char *vn_sysvoice_text(void) { return ""; }
void vn_sysvoice_opus(const uint8_t *in,uint32_t n,int ch) { (void)in;(void)n;(void)ch; }
void vn_opus_decoded(int ch,int samples) { (void)ch;(void)samples; }
void vn_romfs_read(const char *path,const uint8_t *buf,uint64_t n,uint64_t at) {
    (void)buf;(void)n;
    if(path && at==0) LOG("[asset] %s\n",path);
}
int rt_hook(Cpu *c,uint64_t site) { (void)c; FATAL("unregistered VN hook %llx\n",(unsigned long long)site); return 0; }
