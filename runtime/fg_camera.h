// The camera a frame generator needs, from the one matrix Z-A gives (vk_fg_inputs.c): Z-A's constant bank 5 holds the
// view-projection only (vk_dlaa.c D.cam_vp), no separate projection, so near, far, the field of view and the view
// matrix are taken out of it here. No Vulkan, no state: tests/fg_camera_check.c builds and checks it on the host.
//
// Matrices in: row-major doubles, clip = M x position (column vectors), as mv_pass holds them (cur_vp, D.cam_prev).
// Matrices out: column-major floats, clip = M x position, the layout KarPur's SlfgFrame (vk_slfg.h) takes, so read
// as rows they are the row-major matrices Streamline's sl::Constants wants.
//
// The split: VP = P x V, V a rigid transform (rotation and translation) and P a perspective projection
//     | sx  0  cx  0 |
//     |  0 sy  cy  0 |
//     |  0  0  a   b |
//     |  0  0 -1   0 |   (right-handed view space: the camera looks down -z, w = distance in front)
// The whole matrix can be scaled without changing a pixel or a depth, so it is first divided by the length of the w
// row's xyz, which makes that row V's third axis. cx and cy (an off-centre projection, or jitter baked into the
// matrix) are the parts of rows 0 and 1 along that axis; what is left of them is V's first two axes times sx and sy.
// When those three axes are not perpendicular to one another (within FG_CAM_ORTHO_EPS) the matrix is not of this
// form (a shear, an orthographic camera, a matrix of another layout) and proj_ok stays 0; the consumer then has the
// view-projection pair only and uses fallback near/far/FOV values.
//
// Depth: clip z / w = -a + b / d at distance d. Reversed depth (Z-A: GREATER tests, 1 at the near plane) gives
// near = b / (1 + a) and far = b / a (a = 0: an infinite far plane); forward depth near = b / a, far = b / (1 + a).
#pragma once
#include <math.h>
#include <string.h>

#define FG_CAM_ORTHO_EPS 2e-3

typedef struct {
    int ok;                      // cur was given (the frame had a camera)
    int prev_ok;                 // prev was given and both are invertible: the two reprojections below are filled
    int proj_ok;                 // the split worked: proj, view, near, far, fov, aspect are the camera's
    int far_inf;                 // reversed depth with an infinite far plane (far holds FG_CAM_FAR_INF)
    float cur[16], prev[16];     // view-projection of this and the last frame
    float clip_to_prev[16];      // prev x inverse(cur): this frame's clip position to the last frame's
    float prev_to_clip[16];      // cur x inverse(prev)
    float proj[16], view[16];    // P and V of the split (identity when !proj_ok)
    float cx, cy;                // the projection's centre offset (clip units), 0 for a centred camera
    float near_z, far_z;         // world units along the view axis
    float fov_y, aspect;         // radians; width / height of the projection (sy / sx)
    float pos[3], right[3], up[3], fwd[3];   // the camera in the world (from view)
} FgCamera;

#define FG_CAM_FAR_INF 1.0e7f

static inline int fg_inv4(const double *m, double *o) {   // 4x4 inverse (row-major in and out), Gauss-Jordan
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 8; c++) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c])) p = r;
        if (fabs(a[p][c]) < 1e-30) return 0;
        if (p != c)
            for (int k = 0; k < 8; k++) {
                double t = a[c][k];
                a[c][k] = a[p][k], a[p][k] = t;
            }
        double d = a[c][c];
        for (int k = 0; k < 8; k++) a[c][k] /= d;
        for (int r = 0; r < 4; r++)
            if (r != c && a[r][c] != 0) {
                double f = a[r][c];
                for (int k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) o[r * 4 + c] = a[r][c + 4];
    return 1;
}

static inline void fg_mul4(const double *a, const double *b, double *o) {   // row-major o = a x b
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double v = 0;
            for (int k = 0; k < 4; k++) v += a[r * 4 + k] * b[k * 4 + c];
            o[r * 4 + c] = v;
        }
}

static inline void fg_to_cm(const double *rm, float *cm) {   // row-major double to column-major float
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) cm[c * 4 + r] = (float)rm[r * 4 + c];
}

static inline double fg_dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// cur, prev: row-major view-projections (prev NULL: none). depth_inv: 1 for reversed depth.
static inline void fg_camera_derive(const double *cur, const double *prev, int depth_inv, FgCamera *o) {
    static const double ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memset(o, 0, sizeof *o);
    fg_to_cm(ident, o->proj), fg_to_cm(ident, o->view);
    fg_to_cm(ident, o->clip_to_prev), fg_to_cm(ident, o->prev_to_clip);
    if (!cur) return;
    o->ok = 1;
    fg_to_cm(cur, o->cur);
    fg_to_cm(prev ? prev : cur, o->prev);
    double ic[16], ip[16], m[16];
    if (prev && fg_inv4(cur, ic) && fg_inv4(prev, ip)) {
        fg_mul4(prev, ic, m), fg_to_cm(m, o->clip_to_prev);
        fg_mul4(cur, ip, m), fg_to_cm(m, o->prev_to_clip);
        o->prev_ok = 1;
    }
    // the split
    double s = sqrt(cur[12] * cur[12] + cur[13] * cur[13] + cur[14] * cur[14]);
    if (!(s > 1e-12)) return;
    double r0[4], r1[4], r2[4], w[4], v0[4], v1[4], v2[4];
    for (int k = 0; k < 4; k++) r0[k] = cur[k] / s, r1[k] = cur[4 + k] / s, r2[k] = cur[8 + k] / s, w[k] = cur[12 + k] / s;
    for (int k = 0; k < 4; k++) v2[k] = -w[k];   // V's z row: w = -z_view
    double cx = fg_dot3(r0, v2), cy = fg_dot3(r1, v2);   // |v2.xyz| = 1
    for (int k = 0; k < 4; k++) v0[k] = r0[k] - cx * v2[k], v1[k] = r1[k] - cy * v2[k];
    double sx = sqrt(fg_dot3(v0, v0)), sy = sqrt(fg_dot3(v1, v1));
    if (!(sx > 1e-12) || !(sy > 1e-12)) return;
    for (int k = 0; k < 4; k++) v0[k] /= sx, v1[k] /= sy;
    if (fabs(fg_dot3(v0, v1)) > FG_CAM_ORTHO_EPS || fabs(fg_dot3(v0, v2)) > FG_CAM_ORTHO_EPS ||
        fabs(fg_dot3(v1, v2)) > FG_CAM_ORTHO_EPS)
        return;
    // a proper rotation (determinant +1): a y-down clip space (Vulkan) flips the second axis into sy's sign
    double cr[3] = {v0[1] * v1[2] - v0[2] * v1[1], v0[2] * v1[0] - v0[0] * v1[2], v0[0] * v1[1] - v0[1] * v1[0]};
    if (fg_dot3(cr, v2) < 0) {
        sy = -sy;
        for (int k = 0; k < 4; k++) v1[k] = -v1[k];
    }
    double a = fg_dot3(r2, v2), b = r2[3] - a * v2[3];   // row 2 = a * V2 + b * (0 0 0 1)
    double pm[16] = {sx, 0, cx, 0, 0, sy, cy, 0, 0, 0, a, b, 0, 0, -1, 0};
    double vm[16] = {v0[0], v0[1], v0[2], v0[3], v1[0], v1[1], v1[2], v1[3],
                     v2[0], v2[1], v2[2], v2[3], 0, 0, 0, 1};
    // near and far (in clip z / w = -a + b / d)
    double n, f;
    if (depth_inv) {
        n = fabs(1 + a) > 1e-12 ? b / (1 + a) : 0;
        f = fabs(a) > 1e-12 ? b / a : -1;
    } else {
        n = fabs(a) > 1e-12 ? b / a : 0;
        f = fabs(1 + a) > 1e-12 ? b / (1 + a) : -1;
    }
    if (!(n > 0)) return;   // not a camera looking down -z with depth in front of it
    if (f <= 0 || f > FG_CAM_FAR_INF) o->far_inf = depth_inv && f <= 0, f = FG_CAM_FAR_INF;
    o->proj_ok = 1;
    fg_to_cm(pm, o->proj), fg_to_cm(vm, o->view);
    o->cx = (float)cx, o->cy = (float)cy;
    o->near_z = (float)n, o->far_z = (float)f;
    o->fov_y = (float)(2.0 * atan(1.0 / fabs(sy)));
    o->aspect = (float)(fabs(sy) / sx);
    // the camera's position: -R^T t; its axes are V's rows (forward = -z)
    for (int k = 0; k < 3; k++) {
        o->pos[k] = (float)-(v0[k] * v0[3] + v1[k] * v1[3] + v2[k] * v2[3]);
        o->right[k] = (float)v0[k], o->up[k] = (float)v1[k], o->fwd[k] = (float)-v2[k];
    }
}
