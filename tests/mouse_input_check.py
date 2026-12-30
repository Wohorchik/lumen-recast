"""Check the mouse input Z-A runs (runtime/input.c) without game data: scripted counts, menu blocking, recording and
the mouse look's camera angles.

Usage: python tests/mouse_input_check.py --cc <clang.exe> --deps <include directory with SDL3, Vulkan and vma/>
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <assert.h>
#include "input.c"
GfxStats gfx_counters;
InputMap input_map;
// Other input entry points are linked by PE unwind metadata; reaching them is outside this test.
void ikb_cursor_update(void) { abort(); }
int ikb_down(int key) { (void)key; abort(); }
int ikb_escape(void) { abort(); }
void ikb_menu_closed(void) { abort(); }
int cfg_bool(const char *key) { (void)key; abort(); }
void input_pad_pause_gate(int p,uint8_t *d,uint8_t *h,int n) { (void)p;(void)d;(void)h;(void)n; abort(); }
int ikb_other_program(void) { abort(); }
int input_menu_gate(int *h,int open,uint64_t *b,int32_t s[4]) { (void)h;(void)open;(void)b;(void)s;abort(); }
int input_overlay_gate(int *h,uint64_t *b) { (void)h;(void)b;abort(); }
int menu_is_open(void) { abort(); }
void menu_toggle(void) { abort(); }
void menu_perf_cycle(void) { abort(); }
const char *input_action_name(int action) { (void)action;abort(); }
void input_map_configure(void) { abort(); }
void gp_set_log(void (*f)(const char *)) { (void)f; abort(); }
void gp_hints(void) { abort(); }
void gp_poll(GpState *o,uint64_t ms) { (void)o;(void)ms; abort(); }
int gp_rumble(uint16_t l,uint16_t h,uint32_t ms,int t) { (void)l;(void)h;(void)ms;(void)t; abort(); }
int gp_motion_read(float a[3],float g[3],uint32_t *gen) { (void)a;(void)g;(void)gen; abort(); }
void input_actions_resolve(const InputMap *m,const InputPhysicalState *s,int l,InputActionState *o) { (void)m;(void)s;(void)l;(void)o;abort(); }
static const char *script_path;
static uint64_t test_tick;
static int64_t test_world=-1;
const char *cfg_get(const char *key) {
    if (!strcmp(key,"TOTK_INPUT_SCRIPT")) return script_path;
    if (!strcmp(key,"TOTK_INPUT")) return "none";
    return NULL;
}
unsigned cfg_version(void) { return 0; }
double cfg_double(const char *key) { return !strcmp(key,"TOTK_MOUSE_DEG") ? 0.1 : 1; }
uint64_t frame_step_ticks(void) { return test_tick; }
int64_t frame_step_world_us(void) { return test_world; }
void rt_log(const char *fmt, ...) { (void)fmt; }
void plat_mutex_lock(PlatMutex *m) { (void)m; }
void plat_mutex_unlock(PlatMutex *m) { (void)m; }
static int foreground, captured, raw_x, takes;
static uint64_t now=1000000000ull;
int ikb_captured(void) { return captured; }
int ikb_foreground(void) { return foreground; }
void ikb_mouse_take(int32_t *x,int32_t *y) { takes++; *x=raw_x; *y=0; }
uint64_t plat_now_ns(void) { return now; }
void input_mouse_stick(int32_t dx,int32_t dy,double dt,float sens,int32_t out[2]) { (void)dt;(void)sens; out[0]=dx;out[1]=dy; }
static int flick_fed, flick_dx;
void input_mouse_flick_feed(InputMouseFlick *f,int32_t dx,int32_t dy,uint64_t t,int n,int on) { (void)f;(void)dy;(void)t;(void)n;(void)on; flick_fed++; flick_dx+=dx; }
int input_mouse_flick_stick(const InputMouseFlick *f,uint64_t t,int32_t out[2]) { (void)f;(void)t;(void)out; abort(); }
int main(int argc,char **argv) {
    assert(argc==2); script_path=argv[1];
    uint64_t buttons=0; int32_t left[2]={0},right[2]={0},dx,dy;
    test_tick=10;
    for(int i=0;i<3;i++) script_apply(&buttons,left,right);
    input_direct_mouse_sample(1,&dx,&dy);
    assert(dx==123 && dy==-45 && !buttons && !right[0] && !right[1]);
    input_direct_mouse_sample(1,&dx,&dy); assert(!dx && !dy);
    test_tick=20; script_apply(&buttons,left,right);
    g_menu=1; input_direct_mouse_sample(1,&dx,&dy); assert(!dx && !dy);
    g_menu=0; input_direct_mouse_sample(1,&dx,&dy); assert(!dx && !dy);
    test_world=100000;
    for(int i=0;i<3;i++) script_apply(&buttons,left,right);
    rec=tmpfile(); assert(rec); rec_state=1;
    input_direct_mouse_sample(1,&dx,&dy); assert(dx==-100 && dy==50);
    rewind(rec); char line[128]; assert(fgets(line,sizeof line,rec));
    assert(strstr(line,"MOUSE -100 50")); assert(!fgets(line,sizeof line,rec));
    fclose(rec); rec_state=-1;
    puts("mouse input: one-shot script replay, host-menu blocking and raw-count recording passed");

    // The mouse look: the counts reach the camera's yaw and pitch deltas once, 0.1 degrees a count
    static unsigned char camera[0x200];
    float *add=(float *)(camera+0x158);
    Cpu c; memset(&c,0,sizeof c); c.x[0]=(uintptr_t)camera;
    foreground=1;
    test_tick=30; test_world=-1; script_mouse[0]=100; script_mouse[1]=-40;
    rt_za_mouse_look(&c);
    const double rad=0.1*3.14159265358979323846/180.0;
    assert(fabs(add[0]+100*rad)<1e-6 && fabs(add[1]+40*rad)<1e-6);
    rt_za_mouse_look(&c);
    assert(fabs(add[0]+100*rad)<1e-6 && fabs(add[1]+40*rad)<1e-6);
    puts("mouse input: mouse look adds the counts to the camera angles once passed");

    // the sensitivity slider scales the camera too
    add[0]=add[1]=0; mouse_sens=2; script_mouse[0]=100;
    flick_fed=flick_dx=0;
    rt_za_mouse_look(&c);
    assert(flick_fed==1 && flick_dx==100);   // the counts the camera takes also reach the flick (ZL target switch)
    assert(fabs(add[0]+200*rad)<1e-6);
    mouse_sens=1;
    puts("mouse input: mouse sensitivity scales the mouse look passed");

    // The mouse as the right stick: not while the mouse look runs, again once the camera updates stop
    int32_t stick[2];
    captured=1; raw_x=500; takes=0;
    gfx_counters.frames=1; mouse_camera(stick);
    assert(!stick[0] && !stick[1] && !takes);
    now+=200000000ull; gfx_counters.frames=2; mouse_camera(stick);
    assert(stick[0]==500 && !stick[1] && takes==1);
    captured=0; mouse_camera(stick);
    assert(!stick[0] && !stick[1]);
    puts("mouse input: stick emulation off during the mouse look, back after it passed");
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', required=True)
    ap.add_argument('--deps', type=Path, required=True)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix='lumen-mouse-') as tmp:
        folder = Path(tmp)
        (folder / 'layout.h').write_text('#define MOD_MAIN_BASE 0x7000000000ull\n')
        source = folder / 'check.c'
        source.write_text(HARNESS)
        script = folder / 'input.txt'
        script.write_text('10 MOUSE 123 -45\n20 MOUSE 1000 0\n@100 MOUSE -100 50\n')
        exe = folder / ('check.exe' if os.name == 'nt' else 'check')
        link = ['-fuse-ld=lld', '-Wl,--exclude-all-symbols'] if os.name == 'nt' else ['-lm']
        subprocess.run([args.cc, '-O2', '-flto', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                        '-I', str(folder), '-I', str(ROOT / 'runtime'), '-I', str(args.deps),
                        '-I', str(args.deps / 'vma'), str(source), *link, '-o', str(exe)], check=True)
        subprocess.run([str(exe), str(script)], check=True)


if __name__ == '__main__':
    main()
