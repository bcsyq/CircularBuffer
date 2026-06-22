/**
 * @file CircularBuffer.cpp
 * @brief 环形缓冲区实现 - ESP32-S3
 * @time 2026/6/16
 *
 * 实现了一个通用的线程安全环形缓冲区，支持：
 * - 模板设计，支持任意数据类型
 * - FreeRTOS互斥锁保护的线程安全操作
 * - 中断安全的无锁操作（用于ISR）
 * - 覆盖模式和非覆盖模式
 * - 统计信息收集
 */

#include "CircularBuffer.h"

#ifdef ESP32
    #include "esp_log.h"
    static const char* TAG = "CircularBuffer";
#endif


/**
 * @brief 环形缓冲区构造函数
 * @param capacity 缓冲区容量（可存储的最大元素数量）
 * @param config 配置参数（见 CircularBuffer_Config_t）
 *
 * 使用初始化列表初始化所有成员变量：
 *
 * 【缓冲区核心变量】
 * - capacity_  : 缓冲区总容量，固定不变
 * - buffer_    : 实际存储数据的动态数组（在函数体内分配）
 *
 * 【双指针系统】
 * - head_      : 写入指针，指向下一个可写入的位置
 * - tail_      : 读取指针，指向下一个可读取的位置
 * - count_     : 当前已存储的数据元素数量
 *
 * 【配置参数】
 * - overwrite_ : 是否启用覆盖模式（满时覆盖旧数据）
 * - thread_safe_: 是否启用线程安全（使用互斥锁）
 * - timeout_ms_: 操作超时时间（毫秒），0表示不等待
 *
 * 【同步机制】
 * - mutex_     : 互斥锁句柄（FreeRTOS），线程安全模式下使用
 *
 * 【统计信息】
 * - total_pushed_  : 累计写入的总元素数量
 * - total_popped_  : 累计读取的总元素数量
 * - overwrite_count_: 覆盖模式下覆盖旧数据的次数
 * - overflow_count_ : 非覆盖模式下拒绝写入的次数（数据丢弃）
 */
template<typename T>
CircularBuffer<T>::CircularBuffer(size_t capacity, const CircularBuffer_Config_t &config)
    : capacity_(capacity)                   // 缓冲区容量
    , head_(0)                              // 写入指针，指向下一个可写入的位置
    , tail_(0)                              // 读取指针，指向下一个可读取的位置
    , count_(0)                             // 当前已存储的数据元素数量
    , overwrite_(config.overwrite)          // 是否启用覆盖模式（满时覆盖旧数据）
    , thread_safe_(config.thread_safe)      // 是否启用线程安全（使用互斥锁）
    , timeout_ms_(config.timeout_ms)        // 操作超时时间（ms），0表示不等待
    , mutex_(nullptr)                       // 互斥锁句柄（FreeRTOS），线程安全模式下使用
    , total_pushed_(0)                      // 累计写入的总元素数量
    , total_popped_(0)                      // 累计读取的总元素数量
    , overwrite_count_(0)                   // 覆盖模式下覆盖旧数据的次数
    , overflow_count_(0) {                  // 非覆盖模式下拒绝写入的次数（数据丢弃）
    // 分配缓冲区内存: 创建一个能存储 capacity个 T类型元素的数组
    buffer_ = new T[capacity_];

    // 如果启用线程安全, 创建 FreeRTOS互斥锁
    if(thread_safe_) {
#ifdef ESP32
    mutex_ = xSemaphoreCreateMutex();
    if(mutex_ == nullptr) {
        ESP_LOGE(TAG, "创建互斥锁失败");
    }
#else
    // 非 ESP32环境的模拟: 用非空指针表示有效锁
    mutex_ = (SemaphoreHandle_t)1;
#endif
    }
}


/**
 * @brief 析构函数
 *
 * 负责释放缓冲区内存和互斥锁资源，确保没有内存泄漏。
 */
template<typename T>
CircularBuffer<T>::~CircularBuffer() {
    // 释放缓冲区
    if(buffer_) {
        delete[] buffer_;
        buffer_ = nullptr;
    }

    // 删除互斥锁
    if (mutex_) {
#ifdef ESP32
        vSemaphoreDelete(mutex_);
#else
        mutex_ = nullptr;
#endif
    }
}

/**
 * @brief 获取互斥锁
 * @return true 成功获取锁，false 超时或无需加锁
 *
 * 在启用线程安全模式时，使用FreeRTOS的xSemaphoreTake获取互斥锁。
 * 如果未启用线程安全或互斥锁为空，则直接返回true（无需加锁）。
 */
template<typename T>
bool CircularBuffer<T>::lock() const {
    if(!thread_safe_ || mutex_ == nullptr) {
        return true;    // 无需加锁
    }

#ifdef ESP32
    TickType_t timeout = (timeout_ms_ == 0) ? 0 : pdMS_TO_TICKS(timeout_ms_);
    return xSemaphoreTake(mutex_, timeout) == pdTRUE;
#else
    return true;    // 非 ESP32环境模拟
#endif
}

/**
 * @brief 释放互斥锁
 *
 * 在启用线程安全模式时，使用FreeRTOS的xSemaphoreGive释放互斥锁。
 * 如果未启用线程安全或互斥锁为空，则直接返回（无需解锁）。
 */
template<typename T>
void CircularBuffer<T>::unlock() const {
    if(!thread_safe_ || mutex_ == nullptr) {
        return;     // 无需解锁
    }

#ifdef ESP32
    xSemaphoreGive(mutex_);
#endif
}

/**
 * @brief 写入单个数据
 * @param data 要写入的数据（引用传递）
 * @return 错误码：CB_OK成功，CB_ERR_FULL缓冲区满，CB_ERR_TIMEOUT超时
 *
 * 将单个数据元素写入环形缓冲区。
 * 如果缓冲区已满且启用覆盖模式，则覆盖最旧的数据。
 * 如果缓冲区已满且未启用覆盖模式，则返回 CB_ERR_FULL。
 */
template<typename T>
CircularBuffer_Error_t CircularBuffer<T>::push(const T &data) {
    if(!lock()) return CB_ERR_TIMEOUT;

    CircularBuffer_Error_t result = CB_OK;

    if(isFull()) {
        if(overwrite_) {
            // 覆盖模式: 移除最旧的数据
            tail_ = (tail_ + 1) % capacity_;
            count_--;   // 数据计数减 1
            overwrite_count_++; // 记录覆盖次数
#ifdef ESP32
            ESP_LOGE(TAG, "缓冲区已满,正在覆盖旧数据");
#endif
        } else {
            // 非覆盖模式: 拒绝写入
            overflow_count_++;  // 记录溢出次数
            unlock();
            return CB_ERR_FULL;
        }
    }

    // 写入数据
    buffer_[head_] = data;              // 写入数据到 head位置
    head_ = (head_ + 1) % capacity_;    // 移动head指针
    count_++;                           // 增加数据计数
    total_pushed_++;                    // 更新统计信息

    unlock();
    return result;
}

/**
 * @brief 写入多个数据
 * @param data 数据指针（指向要写入的数据数组）
 * @param len 要写入的数据长度（元素数量）
 * @return 实际写入的元素数量
 *
 * 将多个数据元素批量写入环形缓冲区。
 * 如果缓冲区空间不足，根据覆盖模式决定是否覆盖旧数据。
 */
template<typename T>
size_t CircularBuffer<T>::push(const T *data, size_t len) {
    // 空指针或长度为 0直接返回
    if(data == nullptr || len == 0) return 0;

    if(!lock()) return 0;   // 获取互斥锁

    size_t written = 0;     // 记录实际写入的元素数量

    for(size_t i = 0; i < len; ++i) {   // 遍历要写入的每个元素
        if(isFull()) {      // 检查缓冲区是否已满
            if(overwrite_) {     // 覆盖模式
                tail_ = (tail_ + 1) % capacity_;    // 跳过最旧元素
                count_--;                           // 数据计数减1
                overwrite_count_++;                 // 记录覆盖次数
            } else {
                // 非覆盖模式: 停止写入
                break;
            }
        }

        buffer_[head_] = data[i];           // 写入数据
        head_ = (head_ + 1) % capacity_;    // 移动 head指针
        count_++;                           // 更新计数
        total_pushed_++;                    // 更新写入次数
        written++;                          //更新实际写入的元素数量
    }

    unlock();   // 释放互斥锁
    return written;
}

/**
 * @brief 读取单个数据（并移除）
 * @param data 读取的数据存放位置（引用传递）
 * @return 错误码：CB_OK成功，CB_ERR_EMPTY缓冲区空，CB_ERR_TIMEOUT超时
 *
 * 从环形缓冲区读取一个数据元素，并将其从缓冲区中移除。
 */
template<typename T>
CircularBuffer_Error_t CircularBuffer<T>::pop(T &data) {
    // 获取互斥锁
    if(!lock()) return CB_ERR_TIMEOUT;  // 超时返回

    if(isEmpty()) {     // 检查缓冲区是否为空
        unlock();               // 释放互斥锁
        return CB_ERR_EMPTY;    // 缓冲区为空
    }

    data = buffer_[tail_];              // 从tail位置读取数据
    tail_ = (tail_ + 1) % capacity_;    // 移动tail指针
    count_--;                           // 减少数据计数
    total_popped_++;                    // 更新统计信息

    unlock();       // 释放互斥锁
    return CB_OK;   // 成功返回
}

/**
 * @brief 读取多个数据（并移除）
 * @param data 数据存放位置（指向结果数组）
 * @param len 最大读取长度（元素数量）
 * @return 实际读取的元素数量
 *
 * 从环形缓冲区批量读取多个数据元素，并将其从缓冲区中移除。
 * 实际读取数量不会超过当前缓冲区中的数据数量。
 */
template<typename T>
size_t CircularBuffer<T>::pop(T *data, size_t len) {
    // 空指针或长度为 0直接返回
    if(data == nullptr || len == 0) return 0;

    // 获取互斥锁
    if(!lock()) return 0;

    // 计算实际可读取的数量
    size_t to_read = (len > count_) ? count_ : len;

    // 逐个读取数据
    for(size_t i = 0; i < to_read; ++i) {
        data[i] = buffer_[tail_];           // 从tail位置读取数据
        tail_ = (tail_ + 1) % capacity_;    // 移动tail指针
        count_--;                           // 减少数据计数
        total_popped_++;                    // 记录总读取次数
    }

    unlock();       // 释放互斥锁
    return to_read; // 返回实际读取的元素数量
}

/**
 * @brief 查看数据（不移除）
 * @param data 数据存放位置（引用传递）
 * @return 错误码：CB_OK成功，CB_ERR_EMPTY缓冲区空，CB_ERR_TIMEOUT超时
 *
 * 查看环形缓冲区的第一个数据元素，但不移除它。
 * 适用于只需要查看而不消费数据的场景。
 */
template<typename T>
CircularBuffer_Error_t CircularBuffer<T>::peek(T &data) const {
    // 获取互斥锁
    if(!lock()) return CB_ERR_TIMEOUT;  // 超时返回

    // 检查缓冲区是否为空
    if(isEmpty()) {
        unlock();               // 释放互斥锁
        return CB_ERR_EMPTY;    // 缓冲区为空
    }

    data = buffer_[tail_];      // 读取数据但不移除

    unlock();       // 释放互斥锁
    return CB_OK;   // 成功返回
}

/**
 * @brief 中断安全写入（无锁，用于ISR）
 * @param data 要写入的数据
 * @return 错误码：CB_OK成功，CB_ERR_FULL缓冲区满（非覆盖模式）
 *
 * 专为中断服务程序（ISR）设计的写入函数，不使用互斥锁。
 * 注意：此函数假设只有一个ISR写入，且读取操作在任务中进行。
 */
template<typename T>
CircularBuffer_Error_t CircularBuffer<T>::pushFromISR(const T &data) {
    // ISR中不使用互斥锁
    if(isFull()) {
        if(overwrite_) {    // 覆盖模式
            tail_ = (tail_ + 1) % capacity_;
            count_--;
            overwrite_count_++;
        } else {    // 非覆盖模式: 拒绝写入
            overflow_count_++;
            return CB_ERR_FULL;
        }
    }

    // 写入数据
    buffer_[head_] = data;              // 写入数据
    head_ = (head_ + 1) % capacity_;    // 移动head指针
    count_++;                           // 增加数据计数
    total_pushed_++;                    // 记录总写入次数

    return CB_OK;                       // 成功返回
}

/**
 * @brief 中断安全读取（无锁，用于ISR）
 * @param data 读取的数据存放位置
 * @return 错误码：CB_OK成功，CB_ERR_EMPTY缓冲区空
 *
 * 专为中断服务程序（ISR）设计的读取函数，不使用互斥锁。
 * 注意：此函数假设只有一个ISR读取，且写入操作在任务中进行。
 */
template<typename T>
CircularBuffer_Error_t CircularBuffer<T>::popFromISR(T &data) {
    // ISR中不使用互斥锁
    if(isEmpty()) return CB_ERR_EMPTY;      // 返回缓冲区为空

    // 读取数据
    data = buffer_[tail_];              // 从tail位置读取数据
    tail_ = (tail_ + 1) % capacity_;    // 移动tail指针
    count_--;                           // 减少数据计数
    total_popped_++;                    // 记录总读取次数

    return CB_OK;   // 成功返回
}

/**
 * @brief 清空缓冲区
 *
 * 将head、tail指针重置为0，count重置为0，
 * 但不清除实际数据（新数据会覆盖旧数据）。
 */
template<typename T>
void CircularBuffer<T>::clear() {
    // 获取互斥锁
    if(!lock()) return;

    // 重置所有指针和计数
    head_ = 0;      // 重置head指针
    tail_ = 0;      // 重置tail指针
    count_ = 0;     // 重置数据计数

    // 释放互斥锁
    unlock();
}

/**
 * @brief 获取当前数据数量
 * @return 当前缓冲区中的元素数量
 */
template<typename T>
size_t CircularBuffer<T>::size() const {
    return count_;
}

/**
 * @brief 获取缓冲区容量
 * @return 缓冲区的总容量（最大可存储元素数量）
 */
template<typename T>
size_t CircularBuffer<T>::capacity() const {
    return capacity_;
}

/**
 * @brief 判断缓冲区是否为空
 * @return true 为空，false 不为空
 */
template<typename T>
bool CircularBuffer<T>::isEmpty() const {
    return count_ == 0;
}

/**
 * @brief 判断缓冲区是否已满
 * @return true 已满，false 未满
 */
template<typename T>
bool CircularBuffer<T>::isFull() const {
    return count_ >= capacity_;
}

/**
 * @brief 获取可用空间
 * @return 缓冲区剩余可用空间（可写入的元素数量）
 */
template<typename T>
size_t CircularBuffer<T>::available() const {
    return capacity_ - count_;
}

/**
 * @brief 获取统计信息
 * @return Stats结构体，包含各项统计数据
 *
 * 返回缓冲区的使用统计信息，包括：
 * - total_pushed: 累计写入次数
 * - total_popped: 累计读取次数
 * - overwrite_count: 覆盖次数
 * - overflow_count: 溢出次数
 */
template<typename T>
typename CircularBuffer<T>::Stats CircularBuffer<T>::getStats() const {
    Stats stats{};
    stats.total_pushed = total_pushed_;
    stats.total_popped = total_popped_;
    stats.overwrite_count = overwrite_count_;
    stats.overflow_count = overflow_count_;
    return stats;
}

/**
 * @brief 常用类型的模板实例化
 *
 * 预实例化常用的数据类型，避免链接错误。
 * 用户如果需要使用其他类型，需要在使用前实例化。
 */
template class CircularBuffer<uint8_t>;    // 无符号8位整数
template class CircularBuffer<uint16_t>;   // 无符号16位整数
template class CircularBuffer<uint32_t>;   // 无符号32位整数
template class CircularBuffer<int8_t>;     // 有符号8位整数
template class CircularBuffer<int16_t>;    // 有符号16位整数
template class CircularBuffer<int32_t>;    // 有符号32位整数
template class CircularBuffer<float>;      // 单精度浮点数
template class CircularBuffer<double>;     // 双精度浮点数