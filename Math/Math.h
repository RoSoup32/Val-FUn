#pragma once
#include <string>
#include <cmath>

extern float Width;
extern float Height;

#define M_PI (float)3.1415926535

/* 
 *  Standalone D3DMATRIX-compatible struct so Math.h doesn't pull in d3d9.h.
 *  Layout-compatible with D3DMATRIX — can be cast freely.
 */
struct Mat4x4 {
    union {
        struct {
            float _11, _12, _13, _14;
            float _21, _22, _23, _24;
            float _31, _32, _33, _34;
            float _41, _42, _43, _44;
        };
        float m[4][4];
    };
};

class FVector {
public:
    FVector() : x(0.0), y(0.0), z(0.0) {}
    FVector(double _x, double _y, double _z) : x(_x), y(_y), z(_z) {}
    ~FVector() {}

    double x;
    double y;
    double z;

    inline double Dot(const FVector& v) const {
        return x * v.x + y * v.y + z * v.z;
    }

    inline double distance(const FVector& v) const {
        return std::sqrtf(std::powf((float)(v.x - x), 2.0f) +
            std::powf((float)(v.y - y), 2.0f) +
            std::powf((float)(v.z - z), 2.0f));
    }

    FVector operator+(const FVector& v) const {
        return FVector(x + v.x, y + v.y, z + v.z);
    }

    FVector operator-(const FVector& v) const {
        return FVector(x - v.x, y - v.y, z - v.z);
    }

    FVector operator/(double flDiv) const {
        return FVector(x / flDiv, y / flDiv, z / flDiv);
    }

    FVector operator*(double Scale) const {
        return FVector(x * Scale, y * Scale, z * Scale);
    }

    inline double Length() const {
        return sqrtf((float)((x * x) + (y * y) + (z * z)));
    }

    bool operator==(const FVector& other) const {
        return x == other.x && y == other.y && z == other.z;
    }

    FVector& operator-=(const FVector& v) {
        x -= v.x;
        y -= v.y;
        z -= v.z;
        return *this;
    }
};

struct FVector2D {
public:
    double x;
    double y;

    inline FVector2D() : x(0.0), y(0.0) {}
    inline FVector2D(double _x, double _y) : x(_x), y(_y) {}

    inline double Distance(const FVector2D& v) const {
        return sqrtf((float)(((v.x - x) * (v.x - x)) +
            ((v.y - y) * (v.y - y))));
    }

    inline FVector2D operator+(const FVector2D& v) const {
        return FVector2D(x + v.x, y + v.y);
    }

    inline FVector2D operator-(const FVector2D& v) const {
        return FVector2D(x - v.x, y - v.y);
    }
};

inline Mat4x4 MatrixMultiplication(
    const Mat4x4& pM1,
    const Mat4x4& pM2
)
{
    Mat4x4 pOut{};

    pOut._11 = pM1._11 * pM2._11 + pM1._12 * pM2._21 + pM1._13 * pM2._31 + pM1._14 * pM2._41;
    pOut._12 = pM1._11 * pM2._12 + pM1._12 * pM2._22 + pM1._13 * pM2._32 + pM1._14 * pM2._42;
    pOut._13 = pM1._11 * pM2._13 + pM1._12 * pM2._23 + pM1._13 * pM2._33 + pM1._14 * pM2._43;
    pOut._14 = pM1._11 * pM2._14 + pM1._12 * pM2._24 + pM1._13 * pM2._34 + pM1._14 * pM2._44;

    pOut._21 = pM1._21 * pM2._11 + pM1._22 * pM2._21 + pM1._23 * pM2._31 + pM1._24 * pM2._41;
    pOut._22 = pM1._21 * pM2._12 + pM1._22 * pM2._22 + pM1._23 * pM2._32 + pM1._24 * pM2._42;
    pOut._23 = pM1._21 * pM2._13 + pM1._22 * pM2._23 + pM1._23 * pM2._33 + pM1._24 * pM2._43;
    pOut._24 = pM1._21 * pM2._14 + pM1._22 * pM2._24 + pM1._23 * pM2._34 + pM1._24 * pM2._44;

    pOut._31 = pM1._31 * pM2._11 + pM1._32 * pM2._21 + pM1._33 * pM2._31 + pM1._34 * pM2._41;
    pOut._32 = pM1._31 * pM2._12 + pM1._32 * pM2._22 + pM1._33 * pM2._32 + pM1._34 * pM2._42;
    pOut._33 = pM1._31 * pM2._13 + pM1._32 * pM2._23 + pM1._33 * pM2._33 + pM1._34 * pM2._43;
    pOut._34 = pM1._31 * pM2._14 + pM1._32 * pM2._24 + pM1._33 * pM2._34 + pM1._34 * pM2._44;

    pOut._41 = pM1._41 * pM2._11 + pM1._42 * pM2._21 + pM1._43 * pM2._31 + pM1._44 * pM2._41;
    pOut._42 = pM1._41 * pM2._12 + pM1._42 * pM2._22 + pM1._43 * pM2._32 + pM1._44 * pM2._42;
    pOut._43 = pM1._41 * pM2._13 + pM1._42 * pM2._23 + pM1._43 * pM2._33 + pM1._44 * pM2._43;
    pOut._44 = pM1._41 * pM2._14 + pM1._42 * pM2._24 + pM1._43 * pM2._34 + pM1._44 * pM2._44;

    return pOut;
}

inline Mat4x4 Matrix(
    FVector rot,
    FVector origin = FVector(0.0f, 0.0f, 0.0f)
)
{
    const auto rad_pitch = (float)(rot.x * M_PI / 180.0f);
    const auto rad_yaw   = (float)(rot.y * M_PI / 180.0f);
    const auto rad_roll  = (float)(rot.z * M_PI / 180.0f);

    const auto sp = sinf(rad_pitch);
    const auto cp = cosf(rad_pitch);
    const auto sy = sinf(rad_yaw);
    const auto cy = cosf(rad_yaw);
    const auto sr = sinf(rad_roll);
    const auto cr = cosf(rad_roll);

    Mat4x4 m{};

    m.m[0][0] = cp * cy;
    m.m[0][1] = cp * sy;
    m.m[0][2] = sp;
    m.m[0][3] = 0.0f;

    m.m[1][0] = sr * sp * cy - cr * sy;
    m.m[1][1] = sr * sp * sy + cr * cy;
    m.m[1][2] = -sr * cp;
    m.m[1][3] = 0.0f;

    m.m[2][0] = -(cr * sp * cy + sr * sy);
    m.m[2][1] = cy * sr - cr * sp * sy;
    m.m[2][2] = cr * cp;
    m.m[2][3] = 0.0f;

    m.m[3][0] = 0.0f;
    m.m[3][1] = 0.0f;
    m.m[3][2] = 0.0f;
    m.m[3][3] = 1.0f;

    return m;
}

class SDK
{
public:
    struct FMinimalViewInfo
    {
        FVector Location{};
        FVector Rotation{};
        float FOV{};
    };
};

class Camera : public SDK
{
public:

    void GetView();

    FVector2D W2S(const SDK::FMinimalViewInfo& view, FVector world_location)
    {
        const FVector camera_location = view.Location;
        const FVector camera_rotation = view.Rotation;

        const Mat4x4 rotation_matrix = Matrix(camera_rotation);

        const auto& axis_x = rotation_matrix.m[0];
        const auto& axis_y = rotation_matrix.m[1];
        const auto& axis_z = rotation_matrix.m[2];

        const FVector delta = world_location - camera_location;

        const float transformed_x =
            (float)delta.Dot(FVector(axis_y[0], axis_y[1], axis_y[2]));

        const float transformed_y =
            (float)delta.Dot(FVector(axis_z[0], axis_z[1], axis_z[2]));

        float transformed_z =
            (float)delta.Dot(FVector(axis_x[0], axis_x[1], axis_x[2]));

        if (transformed_z < 0.1f)
            return FVector2D(-1, -1);

        float fov_angle = view.FOV;

        if (fov_angle < 1.0f || fov_angle > 170.0f)
            fov_angle = 90.0f;

        const float fov_tan =
            tanf(fov_angle * M_PI / 360.0f);

        const float cx = Width * 0.5f;
        const float cy = Height * 0.5f;

        const float screen_x =
            cx + (transformed_x * (cx / fov_tan) / transformed_z);

        const float screen_y =
            cy - (transformed_y * (cx / fov_tan) / transformed_z);

        if (screen_x < -200.0f || screen_x > Width + 200.0f || screen_y < -200.0f || screen_y > Height + 200.0f)
            return FVector2D(-1, -1);

        return FVector2D(screen_x, screen_y);
    }

    FVector2D w2s(FVector world_location);
};

extern Camera* Cam;
