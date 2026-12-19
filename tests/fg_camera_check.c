// runtime/fg_camera.h: the projection, near, far, field of view and view matrix taken out of a view-projection alone
// (Z-A gives frame generation nothing else), and the two reprojections. Built and run by tests/fg_camera_check.py;
// prints each failure and exits 1 on any.
//
// Cameras are made here from known parts (P x V, V a rotation and a translation), so the split can be checked against
// them: reversed depth with a finite and an infinite far plane, forward depth, Vulkan's y-down clip space, an
// off-centre projection, the whole matrix scaled (the game may store it so), and matrices that are not a perspective
// camera (proj_ok must stay 0).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "fg_camera.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double rel(double a, double b) { return fabs(a - b) / (fabs(b) > 1 ? fabs(b) : 1); }

// row-major view: rotation by yaw (around y) then pitch (around x), camera at pos; looks down -z
static void make_view(double yaw, double pitch, const double pos[3], double *v) {
    double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
    // world-to-camera rotation R = Rx(pitch) * Ry(yaw), rows are the camera's axes in the world
    double ry[9] = {cy, 0, -sy, 0, 1, 0, sy, 0, cy}, rx[9] = {1, 0, 0, 0, cp, sp, 0, -sp, cp}, r[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            r[i * 3 + j] = 0;
            for (int k = 0; k < 3; k++) r[i * 3 + j] += rx[i * 3 + k] * ry[k * 3 + j];
        }
    memset(v, 0, 16 * sizeof *v);
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) v[i * 4 + j] = r[i * 3 + j];
        v[i * 4 + 3] = -(r[i * 3] * pos[0] + r[i * 3 + 1] * pos[1] + r[i * 3 + 2] * pos[2]);
    }
    v[15] = 1;
}

// row-major projection: fov (vertical, radians), aspect, near, far (far <= 0: infinite, reversed only), reversed
// depth or not, y down (Vulkan) or up, centre offset
static void make_proj(double fov, double aspect, double n, double f, int rev, int ydown, double cx, double cy, double *p) {
    double t = 1.0 / tan(fov / 2);
    memset(p, 0, 16 * sizeof *p);
    p[0] = t / aspect, p[2] = cx;
    p[5] = ydown ? -t : t, p[6] = cy;
    // depth = -a + b / d
    double a, b;
    if (rev) {
        if (f <= 0) a = 0, b = n;                  // 1 at near, 0 at infinity
        else a = n / (f - n), b = f * n / (f - n);
    } else a = f / (n - f), b = f * n / (n - f);   // 0 at near, 1 at far
    p[10] = a, p[11] = b, p[14] = -1;
}

static void mul(const double *a, const double *b, double *o) { fg_mul4(a, b, o); }

static void apply(const double *m, const double *v, double *o) {
    for (int r = 0; r < 4; r++) o[r] = m[r * 4] * v[0] + m[r * 4 + 1] * v[1] + m[r * 4 + 2] * v[2] + m[r * 4 + 3] * v[3];
}

static void apply_cm(const float *m, const double *v, double *o) {   // column-major
    for (int r = 0; r < 4; r++) o[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
}

typedef struct { const char *name; double fov, aspect, n, f; int rev, ydown; double cx, cy, scale; } Case;

static void run(const Case *c) {
    double pos[3] = {12.5, 3.25, -40}, pos2[3] = {12.9, 3.3, -39.2};
    double v[16], v2[16], p[16], vp[16], vp2[16];
    make_view(0.7, -0.2, pos, v), make_view(0.72, -0.19, pos2, v2);
    make_proj(c->fov, c->aspect, c->n, c->f, c->rev, c->ydown, c->cx, c->cy, p);
    mul(p, v, vp), mul(p, v2, vp2);
    for (int i = 0; i < 16; i++) vp[i] *= c->scale, vp2[i] *= c->scale;
    FgCamera k;
    fg_camera_derive(vp, vp2, c->rev, &k);
    CHECK(k.ok && k.prev_ok, "%s: ok %d prev_ok %d", c->name, k.ok, k.prev_ok);
    CHECK(k.proj_ok, "%s: the split failed", c->name);
    if (!k.proj_ok) return;
    CHECK(rel(k.fov_y, c->fov) < 1e-5, "%s: fov %.6f, want %.6f", c->name, k.fov_y, c->fov);
    CHECK(rel(k.aspect, c->aspect) < 1e-5, "%s: aspect %.6f, want %.6f", c->name, k.aspect, c->aspect);
    CHECK(rel(k.near_z, c->n) < 1e-4, "%s: near %.6f, want %.6f", c->name, k.near_z, c->n);
    if (c->f > 0) CHECK(rel(k.far_z, c->f) < 1e-3, "%s: far %.3f, want %.3f", c->name, k.far_z, c->f);
    else CHECK(k.far_inf && k.far_z == FG_CAM_FAR_INF, "%s: far %.3f inf %d, want infinite", c->name, k.far_z, k.far_inf);
    if (c->rev && c->f > 0) {   // KarPur's vk_slfg.cpp reads near and far out of proj this way: it gets the same
        float p22 = k.proj[10], p23 = k.proj[14], p32 = k.proj[11], a = p22 / p32;
        CHECK(rel(fabs(p23 / (1 - a)), c->n) < 1e-4 && rel(fabs(p23 / a), c->f) < 1e-3, "%s: KarPur's near/far differ", c->name);
    }
    CHECK(fabs(k.cx - c->cx) < 1e-5 && fabs(k.cy - c->cy) < 1e-5, "%s: centre %.6f %.6f", c->name, k.cx, k.cy);
    for (int i = 0; i < 3; i++)
        CHECK(fabs(k.pos[i] - pos[i]) < 1e-3, "%s: position %d %.5f, want %.5f", c->name, i, k.pos[i], pos[i]);
    // proj x view gives the view-projection back, up to the scale (a projective matrix)
    double pr[16], vw[16], back[16];
    for (int r = 0; r < 4; r++)
        for (int q = 0; q < 4; q++) pr[r * 4 + q] = k.proj[q * 4 + r], vw[r * 4 + q] = k.view[q * 4 + r];
    mul(pr, vw, back);
    double s = vp[14] / back[14], worst = 0;
    for (int i = 0; i < 16; i++) worst = fmax(worst, fabs(back[i] * s - vp[i]) / (fabs(vp[i]) + 1));
    CHECK(worst < 1e-5, "%s: proj x view differs from the view-projection by %.3g", c->name, worst);
    // a world point: its clip position this frame, taken to last frame's by clip_to_prev, matches last frame's
    double wp[4] = {20, 4, -60, 1}, c0[4], c1[4], c1b[4], c0b[4];
    apply(vp, wp, c0), apply(vp2, wp, c1);
    apply_cm(k.clip_to_prev, c0, c1b), apply_cm(k.prev_to_clip, c1, c0b);
    for (int i = 0; i < 3; i++) {
        CHECK(fabs(c1b[i] / c1b[3] - c1[i] / c1[3]) < 1e-4, "%s: clip_to_prev coordinate %d off", c->name, i);
        CHECK(fabs(c0b[i] / c0b[3] - c0[i] / c0[3]) < 1e-4, "%s: prev_to_clip coordinate %d off", c->name, i);
    }
    // depth at the near plane and in front of it: reversed 1 at near, forward 0
    double dpt = c0[2] / c0[3];
    CHECK(dpt > 0 && dpt < 1, "%s: the point's depth %.6f is outside 0..1", c->name, dpt);
    // the camera looks at the point: forward has a positive component toward it
    double to[3] = {wp[0] - pos[0], wp[1] - pos[1], wp[2] - pos[2]};
    double look = k.fwd[0] * to[0] + k.fwd[1] * to[1] + k.fwd[2] * to[2];
    CHECK(look > 0, "%s: forward points away from a point in view", c->name);
}

int main(void) {
    const double deg = 3.14159265358979323846 / 180;
    Case cases[] = {
        {"reversed, finite far", 50 * deg, 16.0 / 9, 0.1, 5000, 1, 0, 0, 0, 1},
        {"reversed, infinite far", 60 * deg, 16.0 / 9, 0.25, 0, 1, 0, 0, 0, 1},
        {"reversed, y down", 45 * deg, 21.0 / 9, 0.5, 20000, 1, 1, 0, 0, 1},
        {"forward depth", 70 * deg, 4.0 / 3, 1, 1000, 0, 0, 0, 0, 1},
        {"off-centre (jitter in the matrix)", 50 * deg, 16.0 / 9, 0.1, 5000, 1, 1, 0.0013, -0.0021, 1},
        {"scaled by 3.7", 55 * deg, 16.0 / 9, 0.3, 3000, 1, 1, 0, 0, 3.7},
        {"scaled by 0.01, y up", 55 * deg, 16.0 / 9, 0.3, 3000, 1, 0, 0, 0, 0.01},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) run(&cases[i]);

    // not a perspective camera: proj_ok stays 0, the rest still filled
    {
        double v[16], p[16], vp[16], pos[3] = {1, 2, 3};
        make_view(0.3, 0.1, pos, v);
        make_proj(50 * deg, 16.0 / 9, 0.1, 5000, 1, 0, 0, 0, p);
        mul(p, v, vp);
        double shear[16];
        memcpy(shear, vp, sizeof shear);
        for (int k = 0; k < 4; k++) shear[k] += 0.3 * vp[4 + k];   // x picks up y: the axes are no longer perpendicular
        FgCamera k;
        fg_camera_derive(shear, NULL, 1, &k);
        CHECK(k.ok && !k.prev_ok && !k.proj_ok, "shear: ok %d prev_ok %d proj_ok %d", k.ok, k.prev_ok, k.proj_ok);
        double ortho[16] = {0.1, 0, 0, 0, 0, 0.1, 0, 0, 0, 0, -0.001, 0.5, 0, 0, 0, 1};   // w row has no xyz
        fg_camera_derive(ortho, ortho, 1, &k);
        CHECK(k.ok && k.prev_ok && !k.proj_ok, "orthographic: proj_ok %d", k.proj_ok);
        CHECK(fabs(k.clip_to_prev[0] - 1) < 1e-6 && fabs(k.clip_to_prev[5] - 1) < 1e-6, "orthographic: same matrix twice is no motion");
        fg_camera_derive(NULL, NULL, 1, &k);
        CHECK(!k.ok && !k.proj_ok && k.proj[0] == 1 && k.view[15] == 1, "no camera: identities");
        double sing[16] = {0};
        fg_camera_derive(vp, sing, 1, &k);
        CHECK(k.ok && !k.prev_ok, "a singular last frame: no reprojection");
    }
    if (fails) {
        printf("%d failure(s)\n", fails);
        return 1;
    }
    printf("fg_camera: all checks passed\n");
    return 0;
}
