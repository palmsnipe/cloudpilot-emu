#ifndef _SCHEDULER_H_
#define _SCHEDULER_H_

#include <cstdint>

#include "Logging.h"
#include "cputil.h"
#include "savestate/savestateAll.h"

#define SCHEDULER_TASK_TIMER 0
#define SCHEDULER_TASK_RTC 1
#define SCHEDULER_TASK_LCD 2
#define SCHEDULER_TASK_I2S 3
#define SCHEDULER_TASK_PCM 4
#define SCHEDULER_TASK_AUX_1 5
#define SCHEDULER_TASK_AUX_2 6
#define SCHEDULER_TASK_AUX_3 7

constexpr uint64_t operator""_sec(unsigned long long seconds) { return seconds * 1000000000ull; }
constexpr uint64_t operator""_msec(unsigned long long mseconds) { return mseconds * 1000000ull; }
constexpr uint64_t operator""_usec(unsigned long long useconds) { return useconds * 1000ull; }
constexpr uint64_t operator""_nsec(unsigned long long nseconds) { return nseconds; }

template <typename T>
class Scheduler {
   public:
    explicit Scheduler(T& dispatchDelegate);

    void ScheduleTask(uint32_t taskType, uint64_t period, uint32_t batchTicks);
    void ScheduleTaskFrequency(uint32_t taskType, uint32_t frequency, uint32_t batchTicks);
    void EnsureTaskFrequency(uint32_t taskType, uint32_t frequency);
    void EnsureTaskPeriod(uint32_t taskType, uint64_t period, uint32_t batchTicks);
    void RescheduleTask(uint32_t taskType, uint32_t batchTicks);
    void RescheduleTaskAtLeast(uint32_t taskType, uint32_t batchTicks);
    // Account for elapsed ticks before changing a batched task's operating mode.
    // The caller delivers the returned ticks; fractional clock phase is retained.
    uint32_t TakePendingTicks(uint32_t taskType, uint32_t nextBatchTicks);
    bool IsDispatchingTask(uint32_t taskType) const { return dispatchingTask == taskType; }
    inline void UnscheduleTask(uint32_t taskType);

    uint64_t CyclesToNextUpdate(uint64_t cyclesPerSecond);

    void Advance(uint64_t cycles, uint64_t cyclesPerSecond);

    uint64_t GetTime() const;
    void StopAfterCurrentTask() { stopAfterCurrentTask = true; }

    template <typename U>
    void Save(U& savestate);

    void Load(SavestateLoader<ChunkType>& loader);

   private:
    template <bool atLeast>
    inline void RescheduleTaskImpl(uint32_t taskType, uint32_t batchTicks);

    template <typename U>
    void DoSaveLoad(U& ChunkHelper, uint32_t version);

   private:
    static constexpr int32_t SCHEDULER_TASK_MAX = SCHEDULER_TASK_AUX_3;
    static constexpr int32_t SCHEDULER_TASK_NONE = 0xff;
    static constexpr uint32_t SAVESTATE_VERSION = 2;

    struct Task {
        uint32_t batchedTicks{0};

        uint64_t period{0};
        uint64_t lastUpdate{0};
        uint64_t nextUpdate{0};
        uint32_t frequency{0};
        uint32_t phase{0};
        uint32_t nextPhase{0};
    };

   private:
    void UpdateNextUpdate();

   private:
    T& dispatchDelegate;

    Task tasks[SCHEDULER_TASK_MAX + 1];
    uint32_t queueBuffer[SCHEDULER_TASK_MAX + 2];
    uint32_t* queue{&queueBuffer[1]};

    uint64_t accTime{0};
    // Fraction of a nanosecond accumulated while converting CPU cycles to time.
    // Its denominator is the CPU frequency used for the most recent advance.
    uint64_t cycleTimeRemainder{0};
    uint64_t cycleTimeFrequency{0};
    uint64_t nextUpdate{1_sec};
    bool stopAfterCurrentTask{false};
    uint32_t dispatchingTask{SCHEDULER_TASK_NONE};
};

///////////////////////////////////////////////////////////////////////////////
// IMPLEMENTATION
///////////////////////////////////////////////////////////////////////////////

template <typename T>
Scheduler<T>::Scheduler(T& dispatchDelegate) : dispatchDelegate(dispatchDelegate) {
    for (int i = -1; i <= SCHEDULER_TASK_MAX; i++) queue[i] = SCHEDULER_TASK_NONE;
}

template <typename T>
void Scheduler<T>::ScheduleTask(uint32_t taskType, uint64_t period, uint32_t batchTicks) {
    Task& task{tasks[taskType]};

    task.period = period;
    task.frequency = task.phase = task.nextPhase = 0;
    task.lastUpdate = accTime;
    task.batchedTicks = 0;

    RescheduleTask(taskType, batchTicks);
}

template <typename T>
void Scheduler<T>::ScheduleTaskFrequency(uint32_t taskType, uint32_t frequency,
                                         uint32_t batchTicks) {
    if (!frequency || frequency > 1_sec) ERR("invalid task frequency");
    Task& task = tasks[taskType];
    task.period = 1_sec / frequency;
    task.frequency = frequency;
    task.phase = task.nextPhase = 0;
    task.lastUpdate = task.nextUpdate = accTime;
    task.batchedTicks = 0;
    RescheduleTask(taskType, batchTicks);
}

template <typename T>
void Scheduler<T>::EnsureTaskFrequency(uint32_t taskType, uint32_t frequency) {
    Task& task = tasks[taskType];
    if (task.frequency == frequency) return;
    if (!frequency || frequency > 1_sec) ERR("invalid task frequency");
    task.period = 1_sec / frequency;
    task.frequency = frequency;
    task.phase = task.nextPhase = 0;
    if (task.batchedTicks) RescheduleTask(taskType, task.batchedTicks);
}

template <typename T>
void Scheduler<T>::EnsureTaskPeriod(uint32_t taskType, uint64_t period, uint32_t batchTicks) {
    const Task& task = tasks[taskType];
    if (task.period != period || task.frequency || !task.batchedTicks)
        ScheduleTask(taskType, period, batchTicks);
}

template <typename T>
void Scheduler<T>::RescheduleTask(uint32_t taskType, uint32_t batchTicks) {
    RescheduleTaskImpl<false>(taskType, batchTicks);
}

template <typename T>
void Scheduler<T>::RescheduleTaskAtLeast(uint32_t taskType, uint32_t batchTicks) {
    RescheduleTaskImpl<true>(taskType, batchTicks);
}

template <typename T>
uint32_t Scheduler<T>::TakePendingTicks(uint32_t taskType, uint32_t nextBatchTicks) {
    Task& task = tasks[taskType];
    if (!task.batchedTicks || IsDispatchingTask(taskType)) return 0;
    uint64_t ticks;
    if (task.frequency) {
        const __uint128_t scaled = (__uint128_t)(accTime - task.lastUpdate) * task.frequency;
        ticks = scaled > task.phase ? (scaled - task.phase) / 1_sec : 0;
    } else {
        ticks = (accTime - task.lastUpdate) / task.period;
    }
    if (ticks > UINT32_MAX) ticks = UINT32_MAX;
    task.lastUpdate += ticks * task.period;
    if (task.frequency) {
        const uint64_t fractional = ticks * (1_sec % task.frequency) + task.phase;
        task.lastUpdate += fractional / task.frequency;
        task.phase = fractional % task.frequency;
    }
    RescheduleTask(taskType, nextBatchTicks);
    return ticks;
}

template <typename T>
template <bool atLeast>
void Scheduler<T>::RescheduleTaskImpl(uint32_t taskType, uint32_t batchTicks) {
    if (batchTicks == 0) return UnscheduleTask(taskType);

    Task& task{tasks[taskType]};

    if constexpr (atLeast) {
        uint64_t accumulatedTicks;
        if (task.frequency) {
            const __uint128_t scaled = (__uint128_t)(accTime - task.lastUpdate) * task.frequency;
            accumulatedTicks = scaled > task.phase ? (scaled - task.phase) / 1_sec : 0;
        } else {
            accumulatedTicks = (accTime - task.lastUpdate) / task.period;
        }
        if (accumulatedTicks > UINT32_MAX) accumulatedTicks = UINT32_MAX;
        if (accumulatedTicks > batchTicks) batchTicks = accumulatedTicks;
    }

    if (task.batchedTicks == 0) {
        if (task.frequency) {
            const __uint128_t scaled = (__uint128_t)(accTime - task.lastUpdate) * task.frequency;
            const uint64_t ticks = scaled > task.phase ? (scaled - task.phase) / 1_sec : 0;
            const __uint128_t fractional = (__uint128_t)ticks * (1_sec % task.frequency) + task.phase;
            task.lastUpdate += ticks * task.period + fractional / task.frequency;
            task.phase = fractional % task.frequency;
        } else {
            task.lastUpdate =
                ((accTime - task.nextUpdate) / task.period) * task.period + task.nextUpdate;
        }
    }

    task.batchedTicks = batchTicks;
    uint64_t nextUpdate;
    if (task.frequency) {
        const uint64_t fractional = (uint64_t)batchTicks * (1_sec % task.frequency) + task.phase;
        task.nextPhase = fractional % task.frequency;
        nextUpdate = task.lastUpdate + (uint64_t)batchTicks * task.period +
                     fractional / task.frequency + (task.nextPhase != 0);
    } else {
        nextUpdate = task.lastUpdate + (uint64_t)batchTicks * task.period;
    }
    task.nextUpdate = nextUpdate;

    int32_t idx = -1;
    bool inserted = false;
    bool deleted = false;
    const uint32_t nextTaskTypeBeforeReschedule = queue[taskType];

    do {
        uint32_t nextTaskType = queue[idx];

        if (nextTaskType == taskType) {
            queue[idx] = nextTaskTypeBeforeReschedule;
            nextTaskType = queue[idx];

            deleted = true;
            if (inserted) break;
        }

        if (!inserted &&
            (nextTaskType > SCHEDULER_TASK_MAX || tasks[nextTaskType].nextUpdate > nextUpdate)) {
            queue[idx] = taskType;
            queue[taskType] = nextTaskType;

            inserted = true;
            if (deleted) break;
        }

        idx = nextTaskType;
    } while (idx <= SCHEDULER_TASK_MAX);

    UpdateNextUpdate();
}

template <typename T>
void Scheduler<T>::UnscheduleTask(uint32_t taskType) {
    tasks[taskType].batchedTicks = 0;

    for (int32_t idx = -1; idx <= SCHEDULER_TASK_MAX; idx = queue[idx]) {
        const uint32_t nextTaskType = queue[idx];

        if (nextTaskType == taskType) {
            queue[idx] = queue[nextTaskType];
            break;
        }
    }

    UpdateNextUpdate();
}

template <typename T>
uint64_t Scheduler<T>::CyclesToNextUpdate(uint64_t cyclesPerSecond) {
    if (!cyclesPerSecond) ERR("invalid CPU frequency");
    if (nextUpdate <= accTime) return 1;

    const uint64_t remainder = cycleTimeFrequency == cyclesPerSecond
                                   ? cycleTimeRemainder
                                   : (cycleTimeFrequency
                                          ? (__uint128_t)cycleTimeRemainder * cyclesPerSecond /
                                                cycleTimeFrequency
                                          : 0);
    const uint64_t delta = nextUpdate - accTime;
    if (delta <= UINT64_MAX / cyclesPerSecond) {
        const uint64_t remaining = delta * cyclesPerSecond - remainder;
        const uint64_t cycles = remaining / 1_sec + (remaining % 1_sec != 0);
        return cycles ? cycles : 1;
    }
    const __uint128_t remaining =
        (__uint128_t)delta * cyclesPerSecond - remainder;
    const __uint128_t cycles = (remaining + 1_sec - 1) / 1_sec;
    return cycles > UINT64_MAX ? UINT64_MAX : (cycles ? (uint64_t)cycles : 1);
}

template <typename T>
void Scheduler<T>::Advance(uint64_t cycles, uint64_t cyclesPerSecond) {
    if (!cyclesPerSecond) ERR("invalid CPU frequency");
    if (cycleTimeFrequency && cycleTimeFrequency != cyclesPerSecond) {
        cycleTimeRemainder = (__uint128_t)cycleTimeRemainder * cyclesPerSecond /
                             cycleTimeFrequency;
    }
    cycleTimeFrequency = cyclesPerSecond;
    if (cycles <= (UINT64_MAX - cycleTimeRemainder) / 1_sec) {
        const uint64_t elapsed = cycles * 1_sec + cycleTimeRemainder;
        accTime += elapsed / cyclesPerSecond;
        cycleTimeRemainder = elapsed % cyclesPerSecond;
    } else {
        const __uint128_t elapsed = (__uint128_t)cycles * 1_sec + cycleTimeRemainder;
        accTime += elapsed / cyclesPerSecond;
        cycleTimeRemainder = elapsed % cyclesPerSecond;
    }
    if (accTime < nextUpdate) return;

    while (true) {
        const uint32_t taskType = queue[-1];
        if (taskType > SCHEDULER_TASK_MAX) break;

        Task& task{tasks[taskType]};

        if (task.nextUpdate > accTime) break;

        dispatchingTask = taskType;
        const uint32_t batchTicks = dispatchDelegate.DispatchTicks(taskType, task.batchedTicks);
        dispatchingTask = SCHEDULER_TASK_NONE;
        task.lastUpdate = task.nextUpdate - (task.frequency && task.nextPhase ? 1 : 0);
        if (task.frequency) task.phase = task.nextPhase;

        RescheduleTaskImpl<false>(taskType, batchTicks);
        if (stopAfterCurrentTask) {
            stopAfterCurrentTask = false;
            break;
        }
    }

    UpdateNextUpdate();
}

template <typename T>
uint64_t Scheduler<T>::GetTime() const {
    return accTime;
}

template <typename T>
void Scheduler<T>::UpdateNextUpdate() {
    if (queue[-1] <= SCHEDULER_TASK_MAX) {
        nextUpdate = tasks[queue[-1]].nextUpdate;
    } else {
        nextUpdate = accTime + 1_sec;
    }
}

template <typename T>
template <typename U>
void Scheduler<T>::Save(U& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::scheduler, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper, SAVESTATE_VERSION);
}

template <typename T>
void Scheduler<T>::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version;
    Chunk* chunk = loader.GetChunkOrFail(ChunkType::scheduler, SAVESTATE_VERSION, "scheduler", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper, version);

    UpdateNextUpdate();
}

template <typename T>
template <typename U>
void Scheduler<T>::DoSaveLoad(U& chunkHelper, uint32_t version) {
    for (size_t i = 0; i <= SCHEDULER_TASK_MAX; i++) {
        Task& task(tasks[i]);

        chunkHelper.Do32(task.batchedTicks)
            .Do64(task.period)
            .Do64(task.lastUpdate)
            .Do64(task.nextUpdate)
            .Do32(queue[i]);
    }

    chunkHelper.Do32(queue[-1]).Do64(accTime);
    for (auto& task : tasks) {
        if (version > 0)
            chunkHelper.Do32(task.frequency).Do32(task.phase).Do32(task.nextPhase);
        else
            task.frequency = task.phase = task.nextPhase = 0;
    }
    if (version >= 2)
        chunkHelper.Do64(cycleTimeRemainder).Do64(cycleTimeFrequency);
    else
        cycleTimeRemainder = cycleTimeFrequency = 0;
}

#endif  // _SCHEDULER_H_
