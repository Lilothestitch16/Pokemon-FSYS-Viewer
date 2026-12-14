// Minimal vector / matrix math (column-major matrices, OpenGL convention).
#pragma once
#include <algorithm>
#include <cmath>

namespace fv {

struct Vec2 { float x = 0, y = 0; };
struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3() = default;
    Vec3(float a, float b, float c) : x(a), y(b), z(c) {}
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    float& operator[](int i) { return (&x)[i]; }
    float operator[](int i) const { return (&x)[i]; }
};
struct Vec4 {
    float x = 0, y = 0, z = 0, w = 0;
    Vec4() = default;
    Vec4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
    float& operator[](int i) { return (&x)[i]; }
    float operator[](int i) const { return (&x)[i]; }
};

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }
inline Vec3 normalize(const Vec3& v) {
    float l = length(v);
    return l > 1e-12f ? v * (1.f / l) : Vec3(0, 0, 1);
}

struct Mat4 {
    float m[16];  // column major: m[col*4+row]
    Mat4() { identity(); }
    void identity() { for (int i = 0; i < 16; ++i) m[i] = (i % 5 == 0) ? 1.f : 0.f; }
    float& at(int r, int c) { return m[c * 4 + r]; }
    float at(int r, int c) const { return m[c * 4 + r]; }
    Mat4 operator*(const Mat4& o) const {
        Mat4 r;
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr) {
                float s = 0;
                for (int k = 0; k < 4; ++k) s += at(rr, k) * o.at(k, c);
                r.at(rr, c) = s;
            }
        return r;
    }
    Mat4 operator*(float s) const { Mat4 r; for (int i = 0; i < 16; ++i) r.m[i] = m[i] * s; return r; }
    Mat4 operator+(const Mat4& o) const { Mat4 r; for (int i = 0; i < 16; ++i) r.m[i] = m[i] + o.m[i]; return r; }
    Vec3 point(const Vec3& p) const {
        return {at(0, 0) * p.x + at(0, 1) * p.y + at(0, 2) * p.z + at(0, 3),
                at(1, 0) * p.x + at(1, 1) * p.y + at(1, 2) * p.z + at(1, 3),
                at(2, 0) * p.x + at(2, 1) * p.y + at(2, 2) * p.z + at(2, 3)};
    }
    Vec3 dir(const Vec3& p) const {
        return {at(0, 0) * p.x + at(0, 1) * p.y + at(0, 2) * p.z,
                at(1, 0) * p.x + at(1, 1) * p.y + at(1, 2) * p.z,
                at(2, 0) * p.x + at(2, 1) * p.y + at(2, 2) * p.z};
    }
    Vec3 translation() const { return {at(0, 3), at(1, 3), at(2, 3)}; }

    static Mat4 zero() { Mat4 r; for (float& v : r.m) v = 0; return r; }
    static Mat4 translate(const Vec3& t) { Mat4 r; r.at(0, 3) = t.x; r.at(1, 3) = t.y; r.at(2, 3) = t.z; return r; }
    static Mat4 scale(const Vec3& s) { Mat4 r; r.at(0, 0) = s.x; r.at(1, 1) = s.y; r.at(2, 2) = s.z; return r; }
    // R = Rz * Ry * Rx (HSD / Maya XYZ euler order)
    static Mat4 rotateXYZ(const Vec3& e) {
        float cx = std::cos(e.x), sx = std::sin(e.x), cy = std::cos(e.y), sy = std::sin(e.y);
        float cz = std::cos(e.z), sz = std::sin(e.z);
        Mat4 r;
        r.at(0, 0) = cy * cz; r.at(0, 1) = sx * sy * cz - cx * sz; r.at(0, 2) = cx * sy * cz + sx * sz;
        r.at(1, 0) = cy * sz; r.at(1, 1) = sx * sy * sz + cx * cz; r.at(1, 2) = cx * sy * sz - sx * cz;
        r.at(2, 0) = -sy;     r.at(2, 1) = sx * cy;                r.at(2, 2) = cx * cy;
        return r;
    }
    static Mat4 fromQuat(float x, float y, float z, float w) {
        float n = std::sqrt(x * x + y * y + z * z + w * w);
        if (n > 0) { x /= n; y /= n; z /= n; w /= n; }
        Mat4 r;
        r.at(0, 0) = 1 - 2 * (y * y + z * z); r.at(0, 1) = 2 * (x * y - z * w); r.at(0, 2) = 2 * (x * z + y * w);
        r.at(1, 0) = 2 * (x * y + z * w); r.at(1, 1) = 1 - 2 * (x * x + z * z); r.at(1, 2) = 2 * (y * z - x * w);
        r.at(2, 0) = 2 * (x * z - y * w); r.at(2, 1) = 2 * (y * z + x * w); r.at(2, 2) = 1 - 2 * (x * x + y * y);
        return r;
    }
    static Mat4 perspective(float fovy, float aspect, float zn, float zf) {
        Mat4 r = zero();
        float f = 1.f / std::tan(fovy / 2);
        r.at(0, 0) = f / aspect; r.at(1, 1) = f;
        r.at(2, 2) = (zf + zn) / (zn - zf); r.at(2, 3) = 2 * zf * zn / (zn - zf);
        r.at(3, 2) = -1;
        return r;
    }
    static Mat4 lookAt(const Vec3& eye, const Vec3& c, const Vec3& up) {
        Vec3 f = normalize(c - eye), s = normalize(cross(f, up)), u = cross(s, f);
        Mat4 r;
        r.at(0, 0) = s.x; r.at(0, 1) = s.y; r.at(0, 2) = s.z; r.at(0, 3) = -dot(s, eye);
        r.at(1, 0) = u.x; r.at(1, 1) = u.y; r.at(1, 2) = u.z; r.at(1, 3) = -dot(u, eye);
        r.at(2, 0) = -f.x; r.at(2, 1) = -f.y; r.at(2, 2) = -f.z; r.at(2, 3) = dot(f, eye);
        return r;
    }
    Mat4 inverse() const;
    Mat4 transposed() const { Mat4 r; for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) r.at(i, j) = at(j, i); return r; }
};

inline Mat4 Mat4::inverse() const {
    const float* a = m;
    float inv[16];
    inv[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    inv[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    inv[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    inv[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    inv[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    inv[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    inv[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    inv[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    inv[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    inv[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    inv[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    inv[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    inv[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    inv[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    inv[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    inv[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    float det = a[0] * inv[0] + a[1] * inv[4] + a[2] * inv[8] + a[3] * inv[12];
    Mat4 r;
    if (std::fabs(det) < 1e-20f) return r;
    det = 1.f / det;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] * det;
    return r;
}

// Decompose an affine matrix into T, R(quaternion xyzw), S.
inline void decompose(const Mat4& M, Vec3& t, Vec4& q, Vec3& s) {
    t = M.translation();
    Vec3 c0{M.at(0, 0), M.at(1, 0), M.at(2, 0)}, c1{M.at(0, 1), M.at(1, 1), M.at(2, 1)}, c2{M.at(0, 2), M.at(1, 2), M.at(2, 2)};
    s = {length(c0), length(c1), length(c2)};
    if (dot(cross(c0, c1), c2) < 0) s.x = -s.x;
    float r[3][3];
    for (int i = 0; i < 3; ++i) {
        r[i][0] = M.at(i, 0) / (s.x ? s.x : 1);
        r[i][1] = M.at(i, 1) / (s.y ? s.y : 1);
        r[i][2] = M.at(i, 2) / (s.z ? s.z : 1);
    }
    float tr = r[0][0] + r[1][1] + r[2][2];
    if (tr > 0) {
        float k = 0.5f / std::sqrt(tr + 1.f);
        q = {(r[2][1] - r[1][2]) * k, (r[0][2] - r[2][0]) * k, (r[1][0] - r[0][1]) * k, 0.25f / k};
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        float k = 2.f * std::sqrt(1.f + r[0][0] - r[1][1] - r[2][2]);
        q = {0.25f * k, (r[0][1] + r[1][0]) / k, (r[0][2] + r[2][0]) / k, (r[2][1] - r[1][2]) / k};
    } else if (r[1][1] > r[2][2]) {
        float k = 2.f * std::sqrt(1.f + r[1][1] - r[0][0] - r[2][2]);
        q = {(r[0][1] + r[1][0]) / k, 0.25f * k, (r[1][2] + r[2][1]) / k, (r[0][2] - r[2][0]) / k};
    } else {
        float k = 2.f * std::sqrt(1.f + r[2][2] - r[0][0] - r[1][1]);
        q = {(r[0][2] + r[2][0]) / k, (r[1][2] + r[2][1]) / k, 0.25f * k, (r[1][0] - r[0][1]) / k};
    }
    float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n > 0) { q.x /= n; q.y /= n; q.z /= n; q.w /= n; }
}


// Splits M into scale, XYZ euler rotation (radians, R = Rz*Ry*Rx) and
// translation so that M = T * R * S. A mirrored matrix gets a negative X
// scale; collapsed (zero-scale) axes are rebuilt from the other two.
inline void decomposeEuler(const Mat4& Min, Vec3& s, Vec3& r, Vec3& t) {
    t = Min.translation();
    Vec3 c0{Min.at(0, 0), Min.at(1, 0), Min.at(2, 0)}, c1{Min.at(0, 1), Min.at(1, 1), Min.at(2, 1)},
        c2{Min.at(0, 2), Min.at(1, 2), Min.at(2, 2)};
    s = {length(c0), length(c1), length(c2)};
    if (dot(cross(c0, c1), c2) < 0) s.x = -s.x;
    if (std::fabs(s.x) < 1e-6f) s.x = 0;
    Vec3 a0 = s.x != 0 ? c0 * (1 / s.x) : Vec3(), a1 = s.y != 0 ? c1 * (1 / s.y) : Vec3(), a2 = s.z != 0 ? c2 * (1 / s.z) : Vec3();
    const float tiny = 1e-6f;
    int zeros = (std::fabs(s.x) < tiny) + (std::fabs(s.y) < tiny) + (std::fabs(s.z) < tiny);
    if (zeros >= 2) { a0 = {1, 0, 0}; a1 = {0, 1, 0}; a2 = {0, 0, 1}; }
    else if (std::fabs(s.x) < tiny) a0 = normalize(cross(a1, a2));
    else if (std::fabs(s.y) < tiny) a1 = normalize(cross(a2, a0));
    else if (std::fabs(s.z) < tiny) a2 = normalize(cross(a0, a1));
    float m[3][3];
    for (int i = 0; i < 3; ++i) { m[i][0] = a0[i]; m[i][1] = a1[i]; m[i][2] = a2[i]; }
    // R = Rz * Ry * Rx; atan2 throughout stays accurate close to gimbal lock
    float cy = std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0]);
    float y = std::atan2(-m[2][0], cy), x, z;
    if (cy > 1e-6f) {
        x = std::atan2(m[2][1], m[2][2]);
        z = std::atan2(m[1][0], m[0][0]);
    } else {
        x = std::atan2(-m[1][2], m[1][1]);
        z = 0;
    }
    r = {x, y, z};
}

}  // namespace fv
