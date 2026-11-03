/*
 * 磁力计（AMG）校准参数（自动生成，勿手改）
 *
 * 数据来源：amg_cali/bias_data.bin（380 字节）
 * 生成方式：python tools/extract_oem_params.py <OEM_SYSTEM_DIR>
 *
 * 格式：整文件是一串 float32（小端），绝大多数为 0，只有下面几组有值。
 *
 * 【置信度说明 —— 务必看】
 *   数值本身是原厂跑 8 字校准后的真实结果，可信；
 *   但【每个 float 的语义】是从布局反推的，权威解释在传感器协处理器
 *   cmh1000 的固件里（代码未开源、逆向未完成）。
 *   因此这些常量只用于"先把校准链路接上"，真机精度仍需实测验证。
 */
#ifndef W2_OEM_CALIB_H
#define W2_OEM_CALIB_H

#ifdef __cplusplus
extern "C" {
#endif

/* BIAS_A：文件偏移 0x0C —— 第一组偏移量（量级 1e-3，看着像 µT 级硬铁偏移） */
#define W2_MAG_BIAS_A_X  (-0.001256f)
#define W2_MAG_BIAS_A_Y  (+0.004866f)
#define W2_MAG_BIAS_A_Z  (-0.004344f)

/* MATRIX_A：文件偏移 0x24 —— 第二组（量级 ~1，像软铁矩阵的一行） */
#define W2_MAG_MATRIX_A_X  (-1.070286f)
#define W2_MAG_MATRIX_A_Y  (+0.354702f)
#define W2_MAG_MATRIX_A_Z  (+0.274371f)

/* BIAS_B：文件偏移 0xF0 —— 第三组偏移量（量级 1e-3） */
#define W2_MAG_BIAS_B_X  (-0.001908f)
#define W2_MAG_BIAS_B_Y  (+0.003574f)
#define W2_MAG_BIAS_B_Z  (-0.002874f)

/* 文件偏移 0xEC：量级 ~32。地球磁场总场强典型 25~65 µT，
 * 故判断为标定时的【参考场强 (µT)】，可用于归一化 / 航向解算 */
#define W2_MAG_FIELD_UT  (32.132812f)

#ifdef __cplusplus
}
#endif

#endif /* W2_OEM_CALIB_H */
