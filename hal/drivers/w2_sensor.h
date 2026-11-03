/*
 * 传感器驱动公共接口
 */
#ifndef W2_SENSOR_H
#define W2_SENSOR_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============ BMI160 六轴 IMU ============ */
typedef struct {
    float ax, ay, az;   /* 加速度 g */
    float gx, gy, gz;   /* 陀螺仪 deg/s */
} w2_imu_data_t;

bool w2_bmi160_init(void);
bool w2_bmi160_read(w2_imu_data_t *out);
/* 读步数计数器（由驱动内部 pedometer 累计） */
uint32_t w2_bmi160_get_steps(void);

/* ============ YAS533 磁力计 ============ */
typedef struct {
    float mx, my, mz;   /* 磁感应强度 uT */
} w2_mag_data_t;

bool w2_yas533_init(void);
bool w2_yas533_read(w2_mag_data_t *out);

/* ============ MT2511 心率 PPG ============ */
bool w2_mt2511_init(void);
/* 启动/停止连续心率测量 */
bool w2_mt2511_start(void);
bool w2_mt2511_stop(void);
/* 读取最新心率（bpm），0=无效 */
uint8_t w2_mt2511_get_hr(void);

#ifdef __cplusplus
}
#endif

#endif /* W2_SENSOR_H */
