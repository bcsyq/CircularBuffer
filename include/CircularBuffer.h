/**
 * @file CircularBuffer.h
 * @brief 环形缓冲区 - ESP32-S3
 * @author 折春半
 * @time 2026/6/16
 *
 * 特性：
 * - 线程安全（FreeRTOS互斥锁保护）
 * - 支持中断安全写入（无锁模式）
 * - 支持覆盖模式和非覆盖模式
 * - 模板设计，支持任意数据类型
 */

#ifndef SD_CIRCULARBUFFER_H
#define SD_CIRCULARBUFFER_H

#include <cstdint>
#include <cstddef>
#include <cstring>

#ifdef ESP32
    #include "freertos/FreeRTOS.h"
    #include "freertos/semphr.h"
    #include "freertos/task.h"
#else
    // 非ESP32环境的模拟定义
    typedef void* SemaphoreHandle_t;
    #define portMAX_DELAY 0xFFFFFFFF
#endif

/**
 * @brief 环形缓冲区错误码
 */
typedef enum {
    CB_OK = 0,              // 操作成功
    CB_ERR_EMPTY = -1,      // 缓冲区为空
    CB_ERR_FULL = -2,       // 缓冲区已满
    CB_ERR_NULL = -3,       // 空指针
    CB_ERR_INVALID = -4,    // 无效参数
    CB_ERR_TIMEOUT = -5     // 超时
} CircularBuffer_Error_t;

/**
 * @brief 环形缓冲区配置
 */
typedef struct {
    bool overwrite;     // 满时是否覆盖旧数据
    bool thread_safe;   // 是否线程安全
    uint32_t timeout_ms;    // 操作超时时间(ms),0表示不等待
} CircularBuffer_Config_t;

/**
 * @brief 环形缓冲区类
 * @tparam T 数据类型
 */
template<typename T>
class CircularBuffer {
public:
    /**
     * @brief 构造函数
     * @param capacity 缓冲区容量
     * @param config 配置参数
     */
    CircularBuffer(size_t capacity, const CircularBuffer_Config_t& config = defaultConfig());

    /**
     * @brief 析构函数
     */
    ~CircularBuffer();

    // 禁止拷贝
    CircularBuffer(const CircularBuffer&) = delete;
    CircularBuffer& operator=(const CircularBuffer&) = delete;

    /**
     * @brief 写入单个数据
     * @param data 要写入的数据
     * @return 错误码
     */
    CircularBuffer_Error_t push(const T& data);

    /**
     * @brief 写入多个数据
     * @param data 数据指针
     * @param len 数据长度
     * @return 实际写入的长度
     */
    size_t push(const T*data, size_t len);

    /**
     * @brief 读取单个数据
     * @param data 读取的数据存放位置
     * @return 错误码
     */
    CircularBuffer_Error_t pop(T& data);

    /**
     * @brief 读取多个数据
     * @param data 数据存放位置
     * @param len 最大读取长度
     * @return 实际读取的数量
     */
    size_t pop(T* data, size_t len);

    /**
     * @brief 查看但不移除数据
     * @param data 数据存放位置
     * @return 错误码
     */
    CircularBuffer_Error_t peek(T& data) const;

    /**
     * @brief 中断安全写入 (无锁,用于ISR)
     * @param data 要写入的数据
     * @return 错误码
     */
    CircularBuffer_Error_t pushFromISR(const T& data);

    /**
     * @brief 中断安全读取 (无锁,用于ISR)
     * @param data 读取的数据存放位置
     * @return 错误码
     */
    CircularBuffer_Error_t popFromISR(T& data);

    /**
     * @brief 清空缓冲区
     */
    void clear();

    /**
     * @brief 获取当前数据数量
     */
    size_t size() const;

    /**
     * @brief 获取缓冲区容量
     */
    size_t capacity() const;

    /**
     * @brief 判断是否为空
     */
    bool isEmpty() const;

    /**
     * @brief 判断是否已满
     */
    bool isFull() const;

    /**
     * @brief 获取可用空间
     */
    size_t available() const;

    /**
     * @brief 获取统计信息
     */
    struct Stats {
        size_t total_pushed;    // 总写入次数
        size_t total_popped;    // 总读取次数
        size_t overwrite_count; // 覆盖次数
        size_t overflow_count;  // 溢出次数 (丢弃的数据)
    };
    Stats getStats() const;

private:
    T* buffer_;                  // 数据存储区
    size_t capacity_;            // 容量
    volatile size_t head_;       // 写入位置
    volatile size_t tail_;       // 读取位置
    volatile size_t count_;      // 当前数据数量

    bool overwrite_;            // 覆盖模式
    bool thread_safe_;          // 线程安全
    uint32_t timeout_ms_;       // 超时时间

    SemaphoreHandle_t mutex_;   // 互斥锁

    // 统计信息
    mutable size_t total_pushed_;
    mutable size_t total_popped_;
    mutable size_t overwrite_count_;
    mutable size_t overflow_count_;

    // 默认配置
    static CircularBuffer_Config_t defaultConfig() {
        CircularBuffer_Config_t config;
        config.overwrite = false;
        config.thread_safe = true;
        config.timeout_ms = 100;  // 默认100ms超时
        return config;
    }

    // 内部加锁/解锁
    bool lock() const;
    void unlock() const;
};

#endif //SD_CIRCULARBUFFER_H
